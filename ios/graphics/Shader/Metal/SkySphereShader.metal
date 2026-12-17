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
skySphereFragmentShader(VertexOut in [[stage_in]],
                        constant const float4 *alpha [[buffer(0)]],
                        constant float4 &cameraPosition [[buffer(1)]],
                        constant float4x4 &inverseVPMatrix [[buffer(2)]],
                        texture2d<half> texture0 [[ texture(0)]],
                        sampler textureSampler [[sampler(0)]],
                        constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    // Transform screen position to Cartesian coordinates
    // Use a finite depth: automatic camera depth can use an infinite far plane.
    float4 posCart = inverseVPMatrix * float4(in.uv.x, -in.uv.y, 0.5, 1.0);
    posCart /= posCart.w;

    // Compute direction relative to the camera
    float3 dirCamera = normalize(posCart.xyz - cameraPosition.xyz);

    // Calculate spherical coordinates (right ascension and declination)
    float rasc = atan2(dirCamera.z, dirCamera.x) + M_PI_F;
    float decl = asin(dirCamera.y);

    // Texture coordinates
    float2 texCoords = float2(
        -(rasc / (2.0 * M_PI_F)) + 1.0,
        -decl / M_PI_F + 0.5
    );

    // Sample the texture
    return fragmentOut(texture0.sample(textureSampler, texCoords), in.position, logDepth);
}

fragment FragmentOut
skySphereLocalFragmentShader(VertexOut in [[stage_in]],
                        constant const float4 *alpha [[buffer(0)]],
                        constant float4 &cameraPosition [[buffer(1)]],
                        constant float4x4 &inverseVPMatrix [[buffer(2)]],
                        texture2d<half> texture0 [[ texture(0)]],
                        sampler textureSampler [[sampler(0)]],
                        constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    // Transform screen position to Cartesian coordinates
    // Use a finite depth: automatic camera depth can use an infinite far plane.
    float4 posCart = inverseVPMatrix * float4(in.uv.x, -in.uv.y, 0.5, 1.0);
    posCart /= posCart.w;

    // Compute direction relative to the camera
    float3 dirCamera = normalize(posCart.xyz - cameraPosition.xyz);

    // Align the panorama with the local tangent frame at the current globe position.
    float3 localUp = normalize(cameraPosition.xyz);
    float3 referenceNorth = abs(localUp.y) > 0.99 ? float3(1.0, 0.0, 0.0) : float3(0.0, 1.0, 0.0);
    float3 localEast = normalize(cross(referenceNorth, localUp));
    float3 localNorth = normalize(cross(localUp, localEast));
    float3 dirLocal = float3(
        dot(dirCamera, localEast),
        dot(dirCamera, localUp),
        dot(dirCamera, localNorth)
    );

    // Calculate spherical coordinates (right ascension and declination)
    float rasc = atan2(dirLocal.z, dirLocal.x) + M_PI_F;
    float decl = asin(dirLocal.y);

    // Texture coordinates
    float2 texCoords = float2(
        -(rasc / (2.0 * M_PI_F)) + 1.0,
        -decl / M_PI_F + 0.5
    );

    // Sample the texture
    return fragmentOut(texture0.sample(textureSampler, texCoords), in.position, logDepth);
}
