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

struct StretchedInstancedVertexOut {
  float4 position [[ position ]];
  float2 uv;
  float4 texureCoordinates;
  float alpha;
  uint stretchInfoIndex;
};

vertex StretchedInstancedVertexOut
stretchInstancedVertexShader(const VertexIn vertexIn [[stage_in]],
                             constant float4x4 &mvpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                             constant float2 *positions [[buffer(2)]],
                             constant float2 *scales [[buffer(3)]],
                             constant float *rotations [[buffer(4)]],
                             constant float4 *texureCoordinates [[buffer(5)]],
                             constant float *alphas [[buffer(6)]],
                             constant float4 &originOffset [[buffer(7)]],
                             uint instanceId [[instance_id]])
{
  const float2 position = positions[instanceId] + originOffset.xy;
  const float2 scale = scales[instanceId];
  const float rotation = rotations[instanceId];

  const float angle = rotation * M_PI_F / 180.0;

  const float4x4 model_matrix = float4x4(
                                         float4(cos(angle) * scale.x, -sin(angle) * scale.x, 0, 0),
                                         float4(sin(angle) * scale.y, cos(angle) * scale.y, 0, 0),
                                         float4(0, 0, 0, 0),
                                         float4(position.x, position.y, 0.0, 1)
                                         );


  const float4x4 matrix = mvpMatrix * model_matrix;

  StretchedInstancedVertexOut out {
    .position = matrix * float4(vertexIn.position.xy, 0.0, 1.0),
    .uv = vertexIn.uv,
    .texureCoordinates = texureCoordinates[instanceId],
    .alpha = alphas[instanceId], 
    .stretchInfoIndex = instanceId
  };

  return out;
}

vertex StretchedInstancedVertexOut
unitSphereStretchInstancedVertexShader(const VertexIn vertexIn [[stage_in]],
                                      constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                                      constant packed_float3 *positions [[buffer(2)]],
                                      constant float2 *scales [[buffer(3)]],
                                      constant float *rotations [[buffer(4)]],
                                      constant float4 *textureCoordinates [[buffer(5)]],
                                      constant float *alphas [[buffer(6)]],
                                      constant float4 &originOffset [[buffer(7)]],
                                      constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
                                      constant float &aspectRatio [[buffer(11)]],
                                      uint instanceId [[instance_id]])
{
    const float3 anchor = positions[instanceId] + originOffset.xyz;
    const float2 scale = scales[instanceId];
    const float angle = rotations[instanceId] * M_PI_F / 180.0;
    const float alpha = alphas[instanceId];
    float4 clip;
    bool visible = alpha > 0.0;
    if (scale.x < 0.0) {
        // Negative X scale marks icon-text-fit backgrounds whose glyphs are
        // projected onto the local map plane. Match the text shader's basis.
        const float3 normal = normalize(anchor + origin.xyz);
        float3 east = cross(float3(0.0, 1.0, 0.0), normal);
        if (dot(east, east) < 1e-18) east = cross(float3(0.0, 0.0, 1.0), normal);
        east = normalize(east);
        const float3 south = cross(east, normal);
        const float2 local = float2(vertexIn.position.x * -scale.x,
                                    -vertexIn.position.y * scale.y);
        const float2 rotated = float2(local.x * cos(angle) - local.y * sin(angle),
                                      local.x * sin(angle) + local.y * cos(angle));
        const float3 world = anchor + normal * (1.0 / 6378137.0)
                             + east * rotated.x + south * rotated.y;
        clip = vpMatrix * float4(world, 1.0);
        visible = visible && clip.w > 0.0;
    } else {
        float4 earthCenter = vpMatrix * float4(-origin.xyz, 1.0);
        float4 screenPosition = vpMatrix * float4(anchor, 1.0);
        earthCenter /= earthCenter.w;
        screenPosition /= screenPosition.w;
        visible = visible && screenPosition.z <= earthCenter.z;
        const float2 quad = vertexIn.position.xy * scale;
        const float2 rotated = float2(cos(angle) * quad.x - sin(angle) * quad.y / aspectRatio,
                                      sin(angle) * quad.x * aspectRatio + cos(angle) * quad.y);
        clip = float4(screenPosition.xy + rotated, 0.0, 1.0);
    }
    return StretchedInstancedVertexOut {
        .position = visible ? clip : float4(-3.0, -3.0, -3.0, -3.0),
        .uv = vertexIn.uv,
        .texureCoordinates = textureCoordinates[instanceId],
        .alpha = visible ? alpha : 0.0,
        .stretchInfoIndex = instanceId
    };
}

fragment FragmentOut
stretchInstancedFragmentShader(StretchedInstancedVertexOut in [[stage_in]],
                               constant float *stretchInfos [[buffer(1)]],
                               texture2d<half> texture0 [[ texture(0)]],
                               sampler textureSampler [[sampler(0)]],
                               constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
  if (in.alpha == 0) {
    discard_fragment();
  }

  const int infoOffset = in.stretchInfoIndex * 10;
  const float scaleX = stretchInfos[infoOffset + 0];
  const float scaleY = stretchInfos[infoOffset + 1];
  const float stretchX0Begin = stretchInfos[infoOffset + 2];
  const float stretchX0End = stretchInfos[infoOffset + 3];
  const float stretchX1Begin = stretchInfos[infoOffset + 4];
  const float stretchX1End = stretchInfos[infoOffset + 5];
  const float stretchY0Begin = stretchInfos[infoOffset + 6];
  const float stretchY0End = stretchInfos[infoOffset + 7];
  const float stretchY1Begin = stretchInfos[infoOffset + 8];
  const float stretchY1End = stretchInfos[infoOffset + 9];

  // All computed in normalized uv space of this single sprite
  float2 texCoordNorm = in.uv;

  // X
  if (stretchX0Begin != stretchX0End) {
    const float sumStretchedX = (stretchX0End - stretchX0Begin) + (stretchX1End - stretchX1Begin);
    const float scaleStretchX = (sumStretchedX * scaleX) / (1.0 - (scaleX - sumStretchedX * scaleX));

    const float totalOffset = min(texCoordNorm.x, stretchX0Begin) // offsetPre0Unstretched
    + (clamp(texCoordNorm.x, stretchX0Begin, stretchX0End) - stretchX0Begin) / scaleStretchX // offset0Stretched
    + (clamp(texCoordNorm.x, stretchX0End, stretchX1Begin) - stretchX0End) // offsetPre1Unstretched
    + (clamp(texCoordNorm.x, stretchX1Begin, stretchX1End) - stretchX1Begin) / scaleStretchX // offset1Stretched
    + (clamp(texCoordNorm.x, stretchX1End, 1.0) - stretchX1End); // offsetPost1Unstretched
    texCoordNorm.x = totalOffset * scaleX;
  }

  // Y
  if (stretchY0Begin != stretchY0End) {
    const float sumStretchedY = (stretchY0End - stretchY0Begin) + (stretchY1End - stretchY1Begin);
    const float scaleStretchY = (sumStretchedY * scaleY) / (1.0 - (scaleY - sumStretchedY * scaleY));

    const float totalOffset = min(texCoordNorm.y, stretchY0Begin) // offsetPre0Unstretched
    + (clamp(texCoordNorm.y, stretchY0Begin, stretchY0End) - stretchY0Begin) / scaleStretchY // offset0Stretched
    + (clamp(texCoordNorm.y, stretchY0End, stretchY1Begin) - stretchY0End) // offsetPre1Unstretched
    + (clamp(texCoordNorm.y, stretchY1Begin, stretchY1End) - stretchY1Begin) / scaleStretchY // offset1Stretched
    + (clamp(texCoordNorm.y, stretchY1End, 1.0) - stretchY1End); // offsetPost1Unstretched
    texCoordNorm.y = totalOffset * scaleY;
  }

  // remap final normalized uv to sprite atlas coordinates

  const half4 color = texture0.sample(textureSampler, in.texureCoordinates.xy + in.texureCoordinates.zw * float2(texCoordNorm.x, 1 - texCoordNorm.y));
  const float a = color.a * in.alpha;
  if (a == 0) {
    discard_fragment();
  }
  return fragmentOut(color * half(in.alpha), in.position, logDepth);
}
