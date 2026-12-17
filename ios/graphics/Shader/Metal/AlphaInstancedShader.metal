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

struct InstancedVertexOut {
    float4 position [[ position ]];
    float2 uv;
    float2 uvOrig;
    float2 uvSize;
    float alpha;
};

vertex InstancedVertexOut
unitSphereAlphaInstancedVertexShader(const VertexIn vertexIn [[stage_in]],
                           constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                           constant float4x4 &mMatrix [[buffer(2)]],
                           constant packed_float3 *positions [[buffer(3)]],
                           constant float2 *scales [[buffer(4)]],
                           constant float *rotations [[buffer(5)]],
                           constant float2 *texureCoordinates [[buffer(6)]],
                           constant float *alphas [[buffer(7)]],
                           constant float2 *offsets [[buffer(8)]],
                           constant float4 &originOffset [[buffer(9)]],
                           constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
                           constant float &aspectRatio [[buffer(11)]],
                           uint instanceId [[instance_id]])
{
    const float3 position = positions[instanceId];
    const float2 scale = scales[instanceId];
    const float2 offset = offsets[instanceId];
    const float rotation = rotations[instanceId];
    float alpha = alphas[instanceId];

    const float angle = rotation * M_PI_F / 180.0;

    float4 earthCenter = vpMatrix * float4(0 - origin.x,
                                           0 - origin.y,
                                           0 - origin.z, 1.0);
    float4 screenPosition = vpMatrix * (float4(position.xyz, 1.0) + originOffset);

    earthCenter /= earthCenter.w;
    screenPosition /= screenPosition.w;

    auto diffCenter = screenPosition - earthCenter;

    if (diffCenter.z > 0) {
        alpha = 0.0;
    }

    // Keep the projected anchor fixed and rotate only the local quad corner (like the text shader);
    // multiplying screenPosition by the rotation instead spins the anchor around the screen center.
    const float sinAngle = sin(angle);
    const float cosAngle = cos(angle);
    const float2 quad = vertexIn.position.xy * scale;
    // Scales are in clip units (width / viewport width, height / viewport height).
    // Convert the cross-axis terms so rotation happens in square screen pixels.
    const float2 rotatedQuad = float2(cosAngle * quad.x - sinAngle * quad.y / aspectRatio,
                                      sinAngle * quad.x * aspectRatio + cosAngle * quad.y);

    InstancedVertexOut out {
        .position = float4(screenPosition.xy + offset + rotatedQuad, 0.0, 1.0),
        .uv = vertexIn.uv,
        .uvOrig = texureCoordinates[instanceId * 2],
        .uvSize = texureCoordinates[instanceId * 2 + 1],
        .alpha = alpha
    };

    return out;
}


fragment FragmentOut
unitSphereAlphaInstancedFragmentShader(InstancedVertexOut in [[stage_in]],
                             texture2d<half> texture0 [[ texture(0)]],
                             sampler textureSampler [[sampler(0)]],
                             constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    const float2 uv = in.uvOrig + in.uvSize * float2(in.uv.x, in.uv.y);
    half4 color = texture0.sample(textureSampler, uv);

    const half a = color.a * in.alpha;

    if (a <= 0) {
       discard_fragment();
    }

    return fragmentOut(color * half(in.alpha), in.position, logDepth);
}

vertex InstancedVertexOut
alphaInstancedVertexShader(const VertexIn vertexIn [[stage_in]],
                           constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                           constant float4x4 &mMatrix [[buffer(2)]],
                           constant float2 * positions [[buffer(3)]],
                           constant float2 *scales [[buffer(4)]],
                           constant float *rotations [[buffer(5)]],
                           constant float2 *texureCoordinates [[buffer(6)]],
                           constant float *alphas [[buffer(7)]],
                           constant float2 *offsets [[buffer(8)]],
                           constant float4 &originOffset [[buffer(9)]],
                           uint instanceId [[instance_id]])
{
  const float2 position = positions[instanceId] + originOffset.xy;
  const float2 scale = scales[instanceId];
  const float2 offset = offsets[instanceId];
  const float rotation = rotations[instanceId];

  const float angle = rotation * M_PI_F / 180.0;

  const float4x4 model_matrix = float4x4(
                                            float4(cos(angle) * scale.x, -sin(angle) * scale.x, 0, 0),
                                            float4(sin(angle) * scale.y, cos(angle) * scale.y, 0, 0),
                                            float4(0, 0, 0, 0),
                                            float4(position + offset, 0.0, 1)
                                            );

  const float4x4 matrix = vpMatrix * model_matrix;

  InstancedVertexOut out {
    .position = matrix * float4(vertexIn.position.xy, 0.0, 1.0),
    .uv = vertexIn.uv,
    .uvOrig = texureCoordinates[instanceId * 2],
    .uvSize = texureCoordinates[instanceId * 2 + 1],
    .alpha = alphas[instanceId]
  };

  return out;

}


fragment FragmentOut
alphaInstancedFragmentShader(InstancedVertexOut in [[stage_in]],
                             texture2d<half> texture0 [[ texture(0)]],
                             sampler textureSampler [[sampler(0)]],
                             constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    const float2 uv = in.uvOrig + in.uvSize * float2(in.uv.x, 1 - in.uv.y);
    half4 color = texture0.sample(textureSampler, uv);

    const half a = color.a * in.alpha;

    if (a <= 0) {
       discard_fragment();
    }

    return fragmentOut(color * half(in.alpha), in.position, logDepth);
}
