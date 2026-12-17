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



fragment FragmentOut
sphereEffectFragmentShader(VertexOut in [[stage_in]],
                           constant const float4 *a [[buffer(0)]],
                           constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    float y1 = in.uv.x;
    float y2 = -in.uv.y;

    // Distance of the view ray from the unit sphere's center. The CPU supplies
    // local ray directions, avoiding cancellation in the projected conic formula.
    float3 direction = normalize(y1 * a[0].xyz + y2 * a[1].xyz + a[2].xyz);
    float R = length(cross(a[3].xyz, direction));

    float L = clamp((R - 1.0) * 5.0, -1.0, 1.0);


    half4 white = half4(1.0,1.0,1.0,1.0);
    half4 blueOut = half4(44.0/255.0,166.0/255.0,1.0,1.0);
    half4 blueClear = half4(0.0,148.0/255.0,1.0,1.0);
    float opacity = 0.7;

    if (L > 0) {
      half t = clamp(L * 2.4, 0.0, 1.0);

        half4 c, c2;
        float alpha, alpha2;

        if(t < 0.5) {
            t = t / 0.5;
            c = white;
            alpha = 1.0;
            c2 = blueOut;
            alpha2 = 0.5;
        } else {
            t = (t - 0.5) / 0.5;
            c = blueOut;
            c2 = blueClear;
            alpha = 0.5;
            alpha2 = 0.0;
        }

        return fragmentOut(((1.0 - t) * alpha + t * alpha2) * ((1.0 - t) * c + t * c2) * opacity,
                           in.position, logDepth);
    }
    else {
        return fragmentOut(half4(1.0, 1.0, 1.0, 1.0) * (1.0 + L * 10.0), in.position, logDepth);
    }

    return fragmentOut(white * opacity, in.position, logDepth);
}
