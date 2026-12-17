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


vertex VertexOut
baseVertexShader(const Vertex3DTextureIn vertexIn [[stage_in]],
                constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                 constant float4x4 &mMatrix [[buffer(2)]],
                 constant float4 &originOffset [[buffer(3)]])
{
    float4x4 modelToWorldCameraCentric = mMatrix;
    modelToWorldCameraCentric[3] += originOffset;
    VertexOut out {
        .position = vpMatrix * (modelToWorldCameraCentric * vertexIn.position),
        .uv = vertexIn.uv
    };

    return out;
}

vertex VertexOut
baseVertexShaderModel(const Vertex3DTextureIn vertexIn [[stage_in]],
                constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                 constant float4x4 &mMatrix [[buffer(2)]],
                 constant float4 &originOffset [[buffer(3)]])
{
    float4x4 modelToWorldCameraCentric = mMatrix;
    modelToWorldCameraCentric[3] += originOffset;
    VertexOut out {
        .position = vpMatrix * (modelToWorldCameraCentric * vertexIn.position),
        .uv = vertexIn.uv
    };

    return out;
}

vertex VertexOut
roundColorVertexShader(const Vertex3DTextureIn vertexIn [[stage_in]],
                       constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                       constant float4x4 &mMatrix [[buffer(2)]],
                       constant float4 &originOffset [[buffer(3)]],
                       constant uint &sizeType [[buffer(5)]],
                       constant float &scalingFactor [[buffer(MC_GLOBAL_SCREEN_PIXEL_FACTOR_BUFFER_INDEX)]])
{
    float4x4 modelToWorldCameraCentric = mMatrix;
    modelToWorldCameraCentric[3] += originOffset;

    float4 scaledPosition = vertexIn.position;
    // 0: map units, 1: screen pixels
    if (sizeType == 1u) {
        scaledPosition.xy *= scalingFactor;
    }

    VertexOut out {
        .position = vpMatrix * (modelToWorldCameraCentric * scaledPosition),
        .uv = vertexIn.uv
    };

    return out;
}

vertex VertexOut
unitSphereRoundColorVertexShader(const Vertex3DTextureIn vertexIn [[stage_in]],
                constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                constant float4x4 &mMatrix [[buffer(2)]],
                constant float4 &originOffset [[buffer(3)]],
                constant float2 &viewportSize [[buffer(4)]],
                constant uint &sizeType [[buffer(5)]],
                constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]])
{
    // 0: map units, 1: screen pixels
    if (sizeType == 0u) {
        float4x4 modelToWorldCameraCentric = mMatrix;
        modelToWorldCameraCentric[3] += originOffset;

        VertexOut out {
            .position = vpMatrix * (modelToWorldCameraCentric * vertexIn.position),
            .uv = vertexIn.uv
        };
        return out;
    }

    float4 earthCenter = vpMatrix * float4(-origin.x, -origin.y, -origin.z, 1.0);
    float4 screenPosition = vpMatrix * float4(originOffset.xyz, 1.0);

    earthCenter /= earthCenter.w;
    screenPosition /= screenPosition.w;

    const bool isVisible = screenPosition.z - earthCenter.z < 0.0;
    const float2 safeViewportSize = max(viewportSize, float2(1.0));
    const float2 screenSize = vertexIn.position.xy * (2.0 / safeViewportSize);

    VertexOut out {
        .position = isVisible
            ? float4(screenPosition.xy + screenSize, screenPosition.z, 1.0)
            : float4(-10.0, -10.0, -10.0, -10.0),
        .uv = vertexIn.uv
    };

    return out;
}

fragment FragmentOut
baseFragmentShader(VertexOut in [[stage_in]],
                      constant float &alpha [[buffer(1)]],
                      texture2d<half> texture0 [[ texture(0)]],
                      sampler textureSampler [[sampler(0)]],
                      constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    half4 color = texture0.sample(textureSampler, in.uv);

    float a = color.a * alpha;

    if (a == 0) {
       discard_fragment();
    }

    return fragmentOut(color * half(alpha), in.position, logDepth);
}


vertex VertexOut
colorVertexShader(const Vertex3DIn vertexIn [[stage_in]],
                  constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                   constant float4x4 &mMatrix [[buffer(2)]],
                  constant float4 &originOffset [[buffer(3)]])
{
    VertexOut out {
        .position = vpMatrix * (float4(vertexIn.position.xyz, 1.0) + originOffset),
    };

    return out;
}

fragment FragmentOut
colorFragmentShader(float4 fragmentPosition [[position]],
                    constant float4 &color [[buffer(1)]],
                    constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    float a = color.a;
    return fragmentOut(float4(color.r * a, color.g * a, color.b * a, a), fragmentPosition, logDepth);
}

vertex MeshLitVertexOut
meshLitVertexShader(const Vertex3DLitIn vertexIn [[stage_in]],
                    constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                    constant float4x4 &mMatrix [[buffer(2)]],
                    constant float4 &originOffset [[buffer(3)]])
{
    float3 cameraCentric = (mMatrix * float4(vertexIn.position.xyz, 1.0)).xyz + originOffset.xyz;
    float3 worldNormal = (mMatrix * float4(vertexIn.normal.xyz, 0.0)).xyz;
    MeshLitVertexOut out {
        .position = vpMatrix * float4(cameraCentric, 1.0),
        .cameraCentricPos = cameraCentric,
        .worldNormal = worldNormal,
        .uv = float2(vertexIn.position.w, vertexIn.normal.w),
        .materialColor = vertexIn.materialColor.rgb,
    };
    return out;
}

fragment FragmentOut
meshLitFragmentShader(MeshLitVertexOut in [[stage_in]],
                      texture2d<float> baseColorMap [[texture(0)]],
                      texture2d<float> normalMap [[texture(1)]],
                      sampler meshSampler [[sampler(0)]],
                      constant float4 &color [[buffer(1)]],
                      constant float4 &sunDirection [[buffer(2)]],
                      constant float4 &cameraPosition [[buffer(3)]],
                      constant float4 &shadingParameters [[buffer(4)]],
                      constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    float4 baseColor = baseColorMap.sample(meshSampler, in.uv);
    float3 albedo = color.rgb * in.materialColor * (baseColor.a > 0 ? baseColor.rgb / baseColor.a : float3(0));
    float3 nTex = normalMap.sample(meshSampler, in.uv).xyz * 2.0 - 1.0;
    float3 N = normalize(in.worldNormal);
    float3 dp1 = dfdx(in.cameraCentricPos);
    float3 dp2 = dfdy(in.cameraCentricPos);
    float2 duv1 = dfdx(in.uv);
    float2 duv2 = dfdy(in.uv);
    float det = duv1.x * duv2.y - duv2.x * duv1.y;
    if (abs(det) > 1e-8) {
        float3 T = normalize(dp1 * duv2.y - dp2 * duv1.y);
        float3 B = normalize(cross(N, T));
        N = normalize(T * nTex.x + B * nTex.y + N * nTex.z);
    }
    float3 L = normalize(sunDirection.xyz);
    float diff = max(dot(N, L), 0.0);
    // Uniform components: ambient strength, specular strength, shininess, padding.
    float ambient = shadingParameters.x;
    float3 dielectric = albedo * (ambient + (1.0 - ambient) * diff);
    // Camera and fragment positions share the render origin; only the highlight follows the view.
    float3 V = normalize(cameraPosition.xyz - in.cameraCentricPos);
    float specular = 0.0;
    if (diff > 0.0 && dot(N, V) > 0.0) {
        float3 H = normalize(L + V);
        specular = shadingParameters.y * pow(max(dot(N, H), 0.0), shadingParameters.z);
    }
    float3 lit = dielectric + float3(specular);
    float a = color.a;
    return fragmentOut(float4(lit * a, a), in.position, logDepth);
}

// Solid colour on displaced quads: the terrain-following background, which writes the terrain depth
// that the draped layers above it test against with their tolerance.
fragment FragmentOut
colorDisplacedFragmentShader(float4 fragmentPosition [[position]],
                             constant float4 &color [[buffer(1)]],
                             constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    float a = color.a;
    return fragmentOut(float4(color.r * a, color.g * a, color.b * a, a), fragmentPosition, logDepth);
}

fragment FragmentOut
wireframeFragmentShader(float4 fragmentPosition [[position]],
                        constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    return fragmentOut(float4(0.0, 0.0, 0.0, 1.0), fragmentPosition, logDepth);
}

fragment FragmentOut
maskFragmentShader(float4 fragmentPosition [[position]],
                   constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
  return fragmentOut(half4(0, 0, 0, 0), fragmentPosition, logDepth);
}

fragment FragmentOut
roundColorFragmentShader(VertexOut in [[stage_in]],
                    constant float4 &fillColor [[buffer(1)]],
                    constant float4 &strokeColor [[buffer(2)]],
                    constant float &innerRadius [[buffer(3)]],
                    constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    const float dist = length(in.uv - float2(0.5));
    const float edgeWidth = fwidth(dist);
    const float innerRadiusTexCoord = innerRadius * 0.5;
    const float outerCoverage = 1.0 - smoothstep(0.5 - edgeWidth, 0.5, dist);
    const float fillCoverage = innerRadiusTexCoord > 0.0
        ? 1.0 - smoothstep(innerRadiusTexCoord - edgeWidth, innerRadiusTexCoord, dist)
        : 0.0;
    const float strokeCoverage = max(outerCoverage - fillCoverage, 0.0);
    const float alpha = fillColor.a * fillCoverage + strokeColor.a * strokeCoverage;

    if (alpha <= 0.0) {
        discard_fragment();
    }

    return fragmentOut(
        float4(fillColor.rgb * fillColor.a * fillCoverage + strokeColor.rgb * strokeColor.a * strokeCoverage, alpha),
        in.position,
        logDepth);
}
