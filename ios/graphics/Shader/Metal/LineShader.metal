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

// stylingIndex packs the style index and the line side into one float:
//   stylingIndex = styleIndex * lineStyleSidePackingFactor + lineSide
// See LineGeometryBuilder::pushLineVertex. Keep this constant in sync with the builder.
constant float lineStyleSidePackingFactor = 100.0;

static inline int unpackLineStyleGroup(float packed) {
    return int(round(packed / lineStyleSidePackingFactor));
}

static inline float unpackLineSide(float packed, int styleGroup) {
    return packed - float(styleGroup) * lineStyleSidePackingFactor;
}

// Low/high signed 16-bit components share the original extrude attribute.
float2 unpackLineExtrude(uint2 packed, uint shift) {
    return float2(as_type<int2>(packed << shift) >> 16) * (2.0 / 32767.0);
}

float3 unpackLineExtrude(uint3 packed, uint shift) {
    return float3(as_type<int3>(packed << shift) >> 16) * (2.0 / 32767.0);
}

struct LineVertexIn {
    float2 position [[attribute(0)]];
    uint2 packedExtrude [[attribute(1)]];
    float lengthPrefix [[attribute(2)]];
    float lengthCorrection [[attribute(3)]];
    float stylingIndex [[attribute(4)]];
};

struct LineVertexUnitSphereIn {
    float3 position [[attribute(0)]];
    uint3 packedExtrude [[attribute(1)]];
    float lengthPrefix [[attribute(2)]];
    float lengthCorrection [[attribute(3)]];
    float stylingIndex [[attribute(4)]];
};

struct LineVertexOut {
    float4 position [[ position ]];
    int stylingIndex;
    float lineSide;
    float verticalFadeHeight;
    float lengthPrefix;
    float lineProgress;
};

struct LineStyling {
  half renderedWidth; // 0
  packed_half4 color; // 1 2 3 4
  packed_half4 gapColor; // 5 6 7 8
  half dashWidth; // 9
  half opacity; // 10
  half blur; // 11
  half width; // 12
  half numDashValues; // 13
  packed_half4 dashArray; // 14 15 16 17
  half dash_fade; // 18
  half dash_animation_speed; // 19
  half offset; // 20
  half dotted; // 21
  half dottedSkew; // 22
  float progressStart;
  float progressScale;
  half vertical;
  half anchor;
  half verticalFade;
} __attribute__((__packed__));


struct SimpleLineVertexOut {
    float4 position [[ position ]];
    int stylingIndex;
    float lineSide;
};

struct SimpleLineStyling {
    half width; // 0
    packed_half4 color; // 1 2 3 4
    half opacity; // 5
    half capType; // 6
} __attribute__((__packed__));

constant float blurRadiusPx = 1.0;


/**

 var numDashValues: char

 var dashArray: [Float]
 */

// render system units covered by one screen pixel at the given clip-space position;
// the focal length is recovered from the y-row of the view-projection matrix
float lineUnitsPerPixel(float4 clipPosition, constant float4x4 &vpMatrix, float2 viewportSize) {
    const float focal = length(float3(vpMatrix[0][1], vpMatrix[1][1], vpMatrix[2][1])); // = 1 / tan(fovY / 2)
    return 2.0 * abs(clipPosition.w) / max(focal * viewportSize.y, 1e-9);
}

// tapers draped lines with distance: full styled pixel width at (and closer than) the
// camera's reference scale, gently narrowing further away so distant lines do not read
// as oversized against the shrinking terrain. 0 = constant pixel width, 1 = world-fixed.
constant float lineDistanceTaper = 0.5;

float lineDistanceTaperFactor(float unitsPerPixel, float scalingFactor) {
    return pow(clamp(scalingFactor / unitsPerPixel, 0.0, 1.0), lineDistanceTaper);
}

// Return a terrain position relative to base, avoiding subtraction of two
// nearly equal absolute sphere positions when measuring a narrow stroke.
float3 lineTerrainOffset(float3 base, float3 extrusion, TerrainDisplacementParams params,
                         constant TerrainFieldParams &field, TerrainFieldLevels levels) {
    const float3 displaced = base + extrusion;
    // Compute the relative squared-radius change without subtracting
    // nearly equal lengths. Rationalize 1 / sqrt(1 + change) - 1
    // so sub-meter strokes retain their radial correction in float.
    const float change = (2.0 * dot(base, extrusion) + dot(extrusion, extrusion)) / dot(base, base);
    const float root = sqrt(1.0 + change);
    const float ratio = 1.0 / root;
    const float radial = -change / (root * (root + 1.0));
    return extrusion * ratio + base * radial
        + sphereElevationOffset(displaced, params, field, levels);
}

// Match constrainLineTerrainWidth in LineTerrainMesh.h and the OpenGL shader.
// Sample the full extrusion once and clamp its displaced vector without changing
// direction. Curved terrain may lie above or below the clamped point.
float4 constrainedLineTerrainOffset(float3 base, float3 offset, float3 extrusion,
                                    float3 centerElevation, TerrainDisplacementParams params,
                                    constant TerrainFieldParams &field, TerrainFieldLevels levels) {
    const float3 center = dot(offset, offset) > 0.0
        ? lineTerrainOffset(base, offset, params, field, levels) : centerElevation;
    const float limit = length(extrusion);
    if (!(limit > 0.0)) return float4(center, 0.0);
    const float3 point = lineTerrainOffset(base, offset + extrusion, params, field, levels);
    const float3 delta = point - center;
    const float distance = length(delta);
    if (distance <= limit) return float4(point, 1.0);
    const float scale = limit / distance;
    return float4(center + delta * scale, scale);
}

vertex SimpleLineVertexOut
unitSphereSimpleLineGroupVertexShader(const LineVertexUnitSphereIn vertexIn [[stage_in]],
                      constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                      constant float &scalingFactor [[buffer(MC_GLOBAL_SCREEN_PIXEL_FACTOR_BUFFER_INDEX)]],
                      constant half *styling [[buffer(3)]],
                      constant float4 &originOffset [[buffer(4)]],
                      constant float4 &tileOrigin [[buffer(5)]],
                      constant TerrainDisplacementParams &terrainDisplacement [[buffer(6)]],
                      constant float2 &viewportSize [[buffer(8)]],
                      constant bool &terrainDraped [[buffer(9)]],
                      constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
                      TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    const float3 extrude = unpackLineExtrude(vertexIn.packedExtrude, 16u);
    const int styleGroup = unpackLineStyleGroup(vertexIn.stylingIndex);
    const float lineSide = unpackLineSide(vertexIn.stylingIndex, styleGroup);
    int styleIndex = (styleGroup & 0xFF) * 7;
    constant SimpleLineStyling *style = (constant SimpleLineStyling *)(styling + styleIndex);

    // extend position in extrude direction by width / 2.0
    float width = style->width / 2.0 * scalingFactor;
    float blur = blurRadiusPx * scalingFactor;

    const float3 elevationOffset = sphereElevationOffset(vertexIn.position + tileOrigin.xyz, terrainDisplacement, terrainField, terrainLevels);
    // World-space lines need perspective-correct pixel widths even without DEM draping.
    {
        // perspective-correct the width so lines keep their pixel size independent
        // of the distance between the draped vertex and the camera
        const float4 clipCenter = vpMatrix * (float4(vertexIn.position + elevationOffset, 1.0) + originOffset);
        const float unitsPerPixel = lineUnitsPerPixel(clipCenter, vpMatrix, viewportSize);
        const float pixelWidth = unitsPerPixel * lineDistanceTaperFactor(unitsPerPixel, scalingFactor);
        width = style->width / 2.0 * pixelWidth;
        blur = blurRadiusPx * pixelWidth;
    }

    float4 extendedPosition = float4(vertexIn.position + extrude * (width + blur), 1.0) + originOffset;
    if (terrainDisplacement.enabled >= 0.5) {
        extendedPosition.xyz = vertexIn.position + originOffset.xyz
            + constrainedLineTerrainOffset(vertexIn.position + tileOrigin.xyz, float3(0.0),
                extrude * (width + blur), elevationOffset, terrainDisplacement, terrainField, terrainLevels).xyz;
    }

    SimpleLineVertexOut out {
        .position = vpMatrix * extendedPosition,
        .stylingIndex = styleIndex,
        .lineSide = lineSide,
    };

    return out;
}

vertex SimpleLineVertexOut
simpleLineGroupVertexShader(const LineVertexIn vertexIn [[stage_in]],
                      constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                      constant float &scalingFactor [[buffer(MC_GLOBAL_SCREEN_PIXEL_FACTOR_BUFFER_INDEX)]],
                      constant half *styling [[buffer(3)]],
                      constant float4 &originOffset [[buffer(4)]],
                      constant float4 &tileOrigin [[buffer(5)]])
{
    const float2 extrude = unpackLineExtrude(vertexIn.packedExtrude, 16u);
    const int styleGroup = unpackLineStyleGroup(vertexIn.stylingIndex);
    const float lineSide = unpackLineSide(vertexIn.stylingIndex, styleGroup);
    int styleIndex = (styleGroup & 0xFF) * 7;
    constant SimpleLineStyling *style = (constant SimpleLineStyling *)(styling + styleIndex);

    // extend position in extrude direction by width / 2.0
    const float width = style->width / 2.0 * scalingFactor;
    const float blur = blurRadiusPx * scalingFactor;

    const float4 extendedPosition = float4(vertexIn.position + extrude * (width + blur), 0.0, 1.0) + originOffset;

    SimpleLineVertexOut out {
        .position = vpMatrix * extendedPosition,
        .stylingIndex = styleIndex,
        .lineSide = lineSide,
    };

    return out;
}

float lineVerticalFadeAlpha(float signedHeight, float renderedWidth, float styleBlur, float fade) {
    // Undo the AA/blur extension to measure height across the painted ribbon.
    float extent = 1.0 + 2.0 * max(1.0, styleBlur) / max(renderedWidth, 1e-6);
    float height = clamp(0.5 * (signedHeight * extent + 1.0), 0.0, 1.0);
    return mix(1.0, (1.0 - height) * (1.0 - height), fade);
}

// lineSide encodes coverage: signed across the strip and radial in a round cap.
float lineBlurAlpha(float lineSide, float styleWidth, float styleBlur, float scaleFactor) {
    float scaledWidth = styleWidth * scaleFactor;
    float halfScaledWidth = scaledWidth / 2.0;
    float scaledBlur = max(blurRadiusPx, styleBlur) * scaleFactor;
    float lineEdgeDistance      = halfScaledWidth - abs(lineSide) * (halfScaledWidth + scaledBlur);
    float otherLineEdgeDistance = halfScaledWidth + abs(lineSide) * (halfScaledWidth + scaledBlur);
    return  smoothstep(-scaledBlur, scaledBlur, lineEdgeDistance)
          * smoothstep(-scaledBlur, scaledBlur, otherLineEdgeDistance) // for lines narrower than blur-diameter (halfWidth < halfBlur), take into account fade towards _other_ edge
          * min(1.0, halfScaledWidth / scaledBlur); // scaling for thin lines to preserve overall "energy"
}

static inline __attribute__((always_inline)) float lineGapBlurAlpha(float lineSide, float styleWidth, float renderedWidth, float styleBlur, float scaleFactor) {
    const float scaledWidth = styleWidth * scaleFactor;
    const float halfScaledWidth = scaledWidth / 2.0;
    const float scaledBlur = max(blurRadiusPx, styleBlur) * scaleFactor;
    const float halfScaledRenderedWidth = renderedWidth * scaleFactor / 2.0;
    const float lineDistance = abs(lineSide) * (halfScaledRenderedWidth + scaledBlur);
    const float casingDistance = abs(lineDistance - (renderedWidth - styleWidth) * scaleFactor / 2.0);
    if (casingDistance >= halfScaledWidth + scaledBlur) {
        return 0.0;
    }
    const float lineEdgeDistance = halfScaledWidth - casingDistance;
    const float otherLineEdgeDistance = halfScaledWidth + casingDistance;
    float alpha = smoothstep(-scaledBlur, scaledBlur, lineEdgeDistance)
                * smoothstep(-scaledBlur, scaledBlur, otherLineEdgeDistance)
                * min(1.0, halfScaledRenderedWidth / scaledBlur);
    if (halfScaledRenderedWidth < scaledBlur) {
        alpha *= smoothstep(-scaledBlur, scaledBlur, halfScaledRenderedWidth + lineDistance);
    }
    return alpha;
}

float positiveModulo(float x, float y) {
    return x - y * floor(x / y);
}

fragment FragmentOut
simpleLineGroupFragmentShader(SimpleLineVertexOut in [[stage_in]],
                        constant half *styling [[buffer(1)]],
                        constant float &scalingFactor [[buffer(MC_GLOBAL_SCREEN_PIXEL_FACTOR_BUFFER_INDEX)]],
                        constant bool &isPassMasked [[buffer(5)]],
                        constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                        constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
  constant SimpleLineStyling *style = (constant SimpleLineStyling *)(styling + in.stylingIndex);

  const half opacity = style->opacity;
  const half colorA = style->color.a;

  const half coverage = lineBlurAlpha(in.lineSide, style->width, 0.0, scalingFactor);
  if (isPassMasked ? coverage < 1.0 : coverage == 0.0) {
    discard_fragment();
  }

  const half a = colorA * opacity * coverage;
  return fragmentOutWithDepthTolerance(
      half4(half3(style->color.rgb), 1.0) * a,
      in.position,
      logDepth,
      depthToleranceMeters);
}



vertex LineVertexOut
unitSphereLineGroupVertexShader(const LineVertexUnitSphereIn vertexIn [[stage_in]],
                      constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                      constant float &scalingFactor [[buffer(MC_GLOBAL_SCREEN_PIXEL_FACTOR_BUFFER_INDEX)]],
                      constant half *styling [[buffer(3)]],
                      constant float4 &originOffset [[buffer(4)]],
                      constant float4 &tileOrigin [[buffer(5)]],
                      constant TerrainDisplacementParams &terrainDisplacement [[buffer(6)]],
                      constant float2 &viewportSize [[buffer(8)]],
                      constant bool &terrainDraped [[buffer(9)]],
                      constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
                      TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    const float3 extrude = unpackLineExtrude(vertexIn.packedExtrude, 16u);
    const float3 offsetExtrude = unpackLineExtrude(vertexIn.packedExtrude, 0u);
    const int styleGroup = unpackLineStyleGroup(vertexIn.stylingIndex);
    const float lineSide = unpackLineSide(vertexIn.stylingIndex, styleGroup);
    int styleIndex = (styleGroup & 0xFF) * (sizeof(LineStyling) / sizeof(half));
    constant LineStyling *style = (constant LineStyling *)(styling + styleIndex);

    // extend position in extrude direction by width / 2.0
    float width = style->renderedWidth / 2.0 * scalingFactor;
    float offset = style->offset * scalingFactor;
    float blur = max(blurRadiusPx, (float)style->blur) * scalingFactor;

    const float3 elevationOffset = sphereElevationOffset(vertexIn.position + tileOrigin.xyz, terrainDisplacement, terrainField, terrainLevels);
    // World-space lines need perspective-correct pixel widths even without DEM draping.
    {
        // perspective-correct the width so lines keep their pixel size independent
        // of the distance between the draped vertex and the camera
        const float4 clipCenter = vpMatrix * (float4(vertexIn.position + elevationOffset, 1.0) + originOffset);
        const float unitsPerPixel = lineUnitsPerPixel(clipCenter, vpMatrix, viewportSize);
        const float pixelWidth = unitsPerPixel * lineDistanceTaperFactor(unitsPerPixel, scalingFactor);
        width = style->renderedWidth / 2.0 * pixelWidth;
        offset = style->offset * pixelWidth;
        blur = max(blurRadiusPx, (float)style->blur) * pixelWidth;
    }

    const bool vertical = style->vertical >= 0.5h;
    const float3 up = normalize(vertexIn.position + tileOrigin.xyz);
    const float3 anchorDirection = vertical ? up : offsetExtrude;
    const float3 anchorShift = -anchorDirection * float(style->anchor) * width;
    float4 extendedPosition = float4(vertexIn.position + offsetExtrude * offset + extrude * (width + blur) + anchorShift, 1.0) + originOffset;
    float extrusionScale = 1.0;
    if (vertical) {
        // Only the (laterally offset) centerline follows terrain. Never sample
        // the raised edges or constrain their radial extrusion to the sphere.
        const float3 center = dot(offsetExtrude * offset, offsetExtrude * offset) > 0.0
            ? lineTerrainOffset(vertexIn.position + tileOrigin.xyz, offsetExtrude * offset,
                terrainDisplacement, terrainField, terrainLevels) : elevationOffset;
        extendedPosition.xyz = vertexIn.position + originOffset.xyz + center + extrude * (width + blur) + anchorShift;
    } else if (terrainDisplacement.enabled >= 0.5) {
        const float4 displaced = constrainedLineTerrainOffset(vertexIn.position + tileOrigin.xyz, offsetExtrude * offset + anchorShift,
            extrude * (width + blur), elevationOffset, terrainDisplacement, terrainField, terrainLevels);
        extendedPosition.xyz = vertexIn.position + originOffset.xyz + displaced.xyz;
        extrusionScale = displaced.w;
    }

    LineVertexOut out {
        .position = vpMatrix * extendedPosition,
        .stylingIndex = styleIndex,
        .lineSide = lineSide,
        // Round caps use lineSide for radial coverage, not signed height.
        .verticalFadeHeight = vertical ? dot(extrude, up) : 0.0,
        .lengthPrefix = vertexIn.lengthPrefix + vertexIn.lengthCorrection * width * extrusionScale,
        .lineProgress = style->progressStart + vertexIn.lengthPrefix * style->progressScale,
    };

    return out;
}

vertex LineVertexOut
lineGroupVertexShader(const LineVertexIn vertexIn [[stage_in]],
                      constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                      constant float &scalingFactor [[buffer(MC_GLOBAL_SCREEN_PIXEL_FACTOR_BUFFER_INDEX)]],
                      constant half *styling [[buffer(3)]],
                      constant float4 &originOffset [[buffer(4)]],
                      constant float4 &tileOrigin [[buffer(5)]])
{
    const float2 extrude = unpackLineExtrude(vertexIn.packedExtrude, 16u);
    const float2 offsetExtrude = unpackLineExtrude(vertexIn.packedExtrude, 0u);
    const int styleGroup = unpackLineStyleGroup(vertexIn.stylingIndex);
    const float lineSide = unpackLineSide(vertexIn.stylingIndex, styleGroup);
    int styleIndex = (styleGroup & 0xFF) * (sizeof(LineStyling) / sizeof(half));
    constant LineStyling *style = (constant LineStyling *)(styling + styleIndex);

    // extend position in extrude direction by width / 2.0
    const float width = style->renderedWidth / 2.0 * scalingFactor;
    float offset = style->offset * scalingFactor;
    const float blur = max(blurRadiusPx, (float)style->blur) * scalingFactor;

    const float4 extendedPosition = float4(vertexIn.position + offsetExtrude * (offset - float(style->anchor) * width) + extrude * (width + blur), 0.0, 1.0) + originOffset;

    LineVertexOut out {
        .position = vpMatrix * extendedPosition,
        .stylingIndex = styleIndex,
        .lineSide = lineSide,
        .verticalFadeHeight = 0.0,
        .lengthPrefix = vertexIn.lengthPrefix + vertexIn.lengthCorrection * width,
        .lineProgress = style->progressStart + vertexIn.lengthPrefix * style->progressScale,
    };

    return out;
}


fragment FragmentOut
lineGroupFragmentShader(LineVertexOut in [[stage_in]],
                        constant half *styling [[buffer(1)]],
                        constant float &time [[buffer(MC_GLOBAL_TIME_BUFFER_INDEX)]],
                        constant float &scalingFactor [[buffer(MC_GLOBAL_SCREEN_PIXEL_FACTOR_BUFFER_INDEX)]],
                        constant float &dashingScalingFactor [[buffer(4)]],
                        constant bool &isPassMasked [[buffer(5)]],
                        constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                        constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]],
                        constant int &gradientEnabled [[buffer(6)]],
                        constant float *trim [[buffer(7)]],
                        texture2d<float> gradient [[texture(0)]])
{
  constant LineStyling *style = (constant LineStyling *)(styling + in.stylingIndex);

  const float opacity = style->opacity;

  if (opacity == 0.0) {
      discard_fragment();
  }


  float blurAlpha = style->renderedWidth > style->width
          ? lineGapBlurAlpha(in.lineSide, style->width, style->renderedWidth, (float)style->blur, scalingFactor)
          : lineBlurAlpha(in.lineSide, style->width, (float)style->blur, scalingFactor);

  if (style->vertical >= 0.5h && style->verticalFade > 0.0h) {
      blurAlpha *= lineVerticalFadeAlpha(in.verticalFadeHeight, float(style->renderedWidth), float(style->blur), float(style->verticalFade));
  }

  if (isPassMasked ? blurAlpha < 1.0 : blurAlpha == 0.0) {
            discard_fragment();
          }

  const float a = style->color.a * opacity * blurAlpha;
  half4 mainColor = half4(half3(style->color.rgb), 1.0) * a;
  if (gradientEnabled > 0) {
      constexpr sampler gradientSampler(coord::normalized, address::clamp_to_edge, filter::linear);
      const float u = (clamp(in.lineProgress, 0.0f, 1.0f) * 255.0f + 0.5f) / 256.0f;
      mainColor = half4(gradient.sample(gradientSampler, float2(u, 0.5f)) * opacity * blurAlpha);
  }

  if (gradientEnabled >= 0) {
      if (trim[1] > trim[0] && in.lineProgress >= trim[0] && in.lineProgress <= trim[1]) {
          float factor = 1.0f;
          if (trim[2] > 0.0f) factor = min(factor, clamp((in.lineProgress - trim[0]) / trim[2], 0.0f, 1.0f));
          if (trim[3] > 0.0f) factor = min(factor, clamp((trim[1] - in.lineProgress) / trim[3], 0.0f, 1.0f));
          mainColor = mix(mainColor, half4(float4(trim[4], trim[5], trim[6], trim[7]) * opacity * blurAlpha), half(factor));
      }
      if (mainColor.a == 0.0h) discard_fragment();
  }

  const int dottedLine = int(style->dotted);
  const half numDash = style->numDashValues;

  if ((dottedLine == 1 || numDash > 0) && (style->dashWidth <= 0.0 || style->width <= 0.0)) {
    discard_fragment();
  }

  if (dottedLine == 1) {
    const float skew = style->dottedSkew;

    const float scaledWidth = style->dashWidth * dashingScalingFactor;

    const float cycleLength = style->dashWidth * dashingScalingFactor * skew;

    const float timeOffset = time * style->dash_animation_speed * scaledWidth;
      const float skewOffset = (1.0 - skew) * style->dashWidth * dashingScalingFactor * 0.5;
    const float positionInCycle = positiveModulo(in.lengthPrefix + timeOffset + skewOffset, 2.0 * cycleLength) / cycleLength * skew;

    const float scalingRatio = scaledWidth / (style->width * scalingFactor);
    float2 pos = float2((positionInCycle * 2.0 - 1.0) * scalingRatio, in.lineSide);

    if(dot(pos, pos) >= 1.0) {
      discard_fragment();
    }
  } else if(numDash > 0) {

    const float aGap = style->gapColor.a * opacity * blurAlpha;
    const half4 gapColor = half4(half3(style->gapColor.rgb), 1.0) * aGap;

    const float scaledWidth = style->dashWidth * dashingScalingFactor;
    const float timeOffset = time * style->dash_animation_speed * scaledWidth;
    const float intraDashPos = positiveModulo(in.lengthPrefix + timeOffset, (float)style->dashArray.w * scaledWidth);

    // here float has to be used for accuracy
    float4 dashArray = float4(style->dashArray) * scaledWidth;
    float dxt = dashArray.x;
    float dyt = dashArray.y;
    float dzt = dashArray.z;
    float dwt = dashArray.w;

    if (style->dash_fade == 0) {
        if ((intraDashPos > dxt && intraDashPos < dyt) || (intraDashPos > dzt && intraDashPos < dwt)) {
          // Simple case without fade
          return fragmentOutWithDepthTolerance(gapColor, in.position, logDepth, depthToleranceMeters);
        } else {
          return fragmentOutWithDepthTolerance(mainColor, in.position, logDepth, depthToleranceMeters);
        }
      }
      else {

          if (intraDashPos > dxt && intraDashPos < dyt) {

              half relG = (intraDashPos - dxt) / (dyt - dxt);
              if (relG < (style->dash_fade * 0.5)) {
                  float wG = relG / (style->dash_fade * 0.5);
                  return fragmentOutWithDepthTolerance(
                      gapColor * wG + mainColor * (1.0 - wG),
                      in.position,
                      logDepth,
                      depthToleranceMeters);
              } else {
                return fragmentOutWithDepthTolerance(gapColor, in.position, logDepth, depthToleranceMeters);
              }
          }

          if (intraDashPos > dzt && intraDashPos < dwt) {

              half relG = (intraDashPos - dzt) / (dwt - dzt);
              if (relG < style->dash_fade) {
                  half wG = relG / style->dash_fade;
                  return fragmentOutWithDepthTolerance(
                      gapColor * wG + mainColor * (1.0 - wG),
                      in.position,
                      logDepth,
                      depthToleranceMeters);
              }
              else if (1.0 - relG < style->dash_fade) {
                  float wG = (1.0 - relG) / style->dash_fade;
                  return fragmentOutWithDepthTolerance(
                      gapColor * wG + mainColor * (1.0 - wG),
                      in.position,
                      logDepth,
                      depthToleranceMeters);
              }
              else {
                return fragmentOutWithDepthTolerance(gapColor, in.position, logDepth, depthToleranceMeters);
              }

          }
      }
  }

  if(mainColor.a == 0) {
    discard_fragment();
  }

  return fragmentOutWithDepthTolerance(mainColor, in.position, logDepth, depthToleranceMeters);
}
