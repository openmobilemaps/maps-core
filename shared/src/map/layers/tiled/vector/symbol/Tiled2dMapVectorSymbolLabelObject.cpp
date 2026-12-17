/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorSymbolLabelObject.h"
#include "TextHelper.h"
#include "DateHelper.h"
#include "Vec3DHelper.h"
#include "SymbolAnimationCoordinator.h"
#include "Tiled2dMapVectorStyleParser.h"
#include "fast_atan2.h"
#include "Matrix.h"
#include "MapCamera3d.h"
#include "CoordinateSystemIdentifiers.h"
#include "MapPitchedLabelProjection.h"

#include "TrigonometryLUT.h"

Tiled2dMapVectorSymbolLabelObject::Tiled2dMapVectorSymbolLabelObject(const std::shared_ptr<CoordinateConversionHelperInterface> &converter,
                                                                     const std::shared_ptr<FeatureContext> featureContext,
                                                                     const std::shared_ptr<SymbolVectorLayerDescription> &description,
                                                                     const std::vector<FormattedStringEntry> &text,
                                                                     const std::string &fullText,
                                                                     const ::Vec2D &coordinate,
                                                                     const std::shared_ptr<SymbolLineGeometryCache> &lineGeometryCache,
                                                                     const std::unordered_map<std::string, int> &glyphIndex,
                                                                     const Anchor &textAnchor,
                                                                     const TextJustify &textJustify,
                                                                     const std::shared_ptr<FontLoaderResult> fontResult,
                                                                     const double radialOffset,
                                                                     const double lineHeight,
                                                                     const double letterSpacing,
                                                                     const int64_t maxCharacterWidth,
                                                                     const double maxCharacterAngle,
                                                                     const SymbolAlignment rotationAlignment,
                                                                     const TextSymbolPlacement &textSymbolPlacement,
                                                                     std::shared_ptr<SymbolAnimationCoordinator> animationCoordinator,
                                                                     const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager,
                                                                     double dpFactor,
                                                                     bool is3d,
                                                                     const Vec3D &tileOrigin,
                                                                     const uint16_t styleIndex,
                                                                     const int32_t systemIdentifier)
        : textSymbolPlacement(textSymbolPlacement),
          rotationAlignment(rotationAlignment),
          featureContext(featureContext),
          description(description),
          lineHeight(lineHeight),
          letterSpacing(letterSpacing),
          maxCharacterAngle(maxCharacterAngle),
          textAnchor(textAnchor),
          textJustify(textJustify),
          radialOffset(radialOffset),
          fontResult(fontResult),
          fullText(fullText),
          lineGeometryCache(lineGeometryCache),
          referencePoint(Vec3DHelper::toVec(converter->convertToRenderSystem(Vec2DHelper::toCoord(coordinate, systemIdentifier)))),
          animationCoordinator(animationCoordinator),
          stateManager(featureStateManager),
          dpFactor(dpFactor),
          is3d(is3d),
          tileOrigin(tileOrigin),
          positionSize(is3d ? 3 : 2),
          styleIndex(styleIndex) {

    assert((styleIndex & MapPitchedLabelProjection::styleIndexFlag) == 0);

    if (const auto space = glyphIndex.find(" "); space != glyphIndex.end()) {
        spaceIndex = space->second;
        spaceAdvance = fontResult->fontData->glyphs[spaceIndex].advance.x;
    }

    std::vector<BreakResult> breaks = {};
    if(textSymbolPlacement == TextSymbolPlacement::POINT) {
        std::vector<std::string> letters;

        for (const auto &entry: text) {
            const auto splitText = TextHelper::splitWstring(entry.text);
            std::copy(splitText.begin(), splitText.end(), std::back_inserter(letters));
        }

        breaks = TextHelper::bestBreakIndices(letters, maxCharacterWidth);
    }

    lineEndIndices.push_back(0); // one is always needed

    int currentLetterIndex = 0;
    for (const auto &entry: text) {
        for (const auto &c : TextHelper::splitWstring(entry.text)) {
            const auto glyph = glyphIndex.find(c);
            const bool found = glyph != glyphIndex.end();
            const int index = found ? glyph->second : -1;
            const bool isSpace = found && index == spaceIndex;

            if(textSymbolPlacement == TextSymbolPlacement::POINT) {
                // check for line breaks in point texts
                auto it = std::find_if(breaks.begin(), breaks.end(), [&](const auto& v) { return v.index == currentLetterIndex; });
                if(it != breaks.end()) {
                    // add line break
                    if(it->keepLetter && found) {
                        if (!isSpace) {
                            characterCount += 1;
                        }
                        splittedTextInfo.emplace_back(index, entry.scale);
                    }
                    // use -1 as line break
                    lineEndIndices.push_back(0.0);
                    splittedTextInfo.emplace_back(-1, entry.scale);
                } else {
                    // just add it
                    if(found) {
                        if (!isSpace) {
                            characterCount += 1;
                        }
                        splittedTextInfo.emplace_back(index, entry.scale);
                    }
                }
            } else {
                // non-point symbols: just add it if found, no line breaks possible
                if(found) {
                    if (!isSpace) {
                        characterCount += 1;
                    }
                    splittedTextInfo.emplace_back(index, entry.scale);
                }
            }

            currentLetterIndex++;
        }
    }

    numSymbols = (int)splittedTextInfo.size();

    if (lineGeometryCache) {
        for (const auto &i : splittedTextInfo) {
            if (i.glyphIndex < 0 || i.glyphIndex == spaceIndex) {
                unscaledLineAdvance += spaceAdvance * i.scale;
            } else {
                const auto &glyph = fontResult->fontData->glyphs[i.glyphIndex];
                unscaledLineAdvance += glyph.advance.x * i.scale * (1.0 + letterSpacing);
            }
        }

        if (is3d) {
            const auto &c = referencePoint;
            double sinX, cosX, sinY, cosY;
            lut::sincos(c.y, sinY, cosY);
            lut::sincos(c.x, sinX, cosX);

            cartesianReferencePoint.x = c.z * sinY * cosX;
            cartesianReferencePoint.y = c.z * cosY;
            cartesianReferencePoint.z = -c.z * sinY * sinX;
        } else {
            currentReferencePointIndex = findReferencePointIndices();
        }
    }

    precomputeMedianIfNeeded();

    if (textJustify == TextJustify::AUTO) {
        switch (textAnchor) {
            case Anchor::TOP_LEFT:
            case Anchor::LEFT:
            case Anchor::BOTTOM_LEFT:
                this->textJustify = TextJustify::LEFT;
                break;
            case Anchor::TOP_RIGHT:
            case Anchor::RIGHT:
            case Anchor::BOTTOM_RIGHT:
                this->textJustify = TextJustify::RIGHT;
                break;
            case Anchor::CENTER:
            case Anchor::TOP:
            case Anchor::BOTTOM:
                this->textJustify = TextJustify::CENTER;
                break;
        }
    }

    const auto &usedKeys = description->getUsedKeys();
    isStyleStateDependant = usedKeys.isStateDependant();
}

void Tiled2dMapVectorSymbolLabelObject::precomputeMedianIfNeeded() {
    if(lineGeometryCache && (rotationAlignment != SymbolAlignment::VIEWPORT)) {
        return;
    }

    // calculate medians if not on line
    std::vector<double> heights;

    const auto &glyphs = fontResult->fontData->glyphs;
    int baseLineStartIndex = 0;

    auto penY = -lineHeight * 0.25;

    int c = 0;
    for(const auto &i : splittedTextInfo) {
        if(i.glyphIndex >= 0) {
            assert(i.glyphIndex < glyphs.size());
            const auto &d = glyphs[i.glyphIndex];

            auto scale = i.scale;
            auto size = Vec2D(d.boundingBoxSize.x * scale, d.boundingBoxSize.y * scale);
            auto bearing = Vec2D(d.bearing.x * scale, d.bearing.y * scale);
            // auto advance = Vec2D(d.advance.x * scale, d.advance.y * scale);

            if(i.glyphIndex != spaceIndex) {
                auto y = penY - bearing.y;
                auto yh = y + size.y;
                heights.emplace_back(yh);
                c++;
            }
        } else if(i.glyphIndex == -1) {
            baseLineStartIndex = c;
            penY += lineHeight;
        } else {
            assert(false);
        }
    }

    // Last line is a new line or there are no heights,
    // just take where the penY is at the end
    int lastLineLength = c - baseLineStartIndex;
    if(lastLineLength == 0) {
        medianLastBaseLine = penY;
        return;
    }

    // Otherwise compute the median indices
    std::sort(
        heights.begin() + baseLineStartIndex,
        heights.begin() + c
    );

    int medianOffset = lastLineLength / 2;
    int median = baseLineStartIndex + medianOffset;

    if (lastLineLength % 2 == 0) {
        double medianBaseLineLow = heights[median - 1];
        double medianBaseLineHigh = heights[median];
        medianLastBaseLine = 0.5 * (medianBaseLineHigh + medianBaseLineLow);
    } else {
        medianLastBaseLine = heights[median];
    }
}

void Tiled2dMapVectorSymbolLabelObject::updateLayerDescription(const std::shared_ptr<SymbolVectorLayerDescription> layerDescription) {
    this->description = layerDescription;
    const auto &usedKeys = description->getUsedKeys();
    isStyleStateDependant = usedKeys.isStateDependant();
    lastZoomEvaluation = -1;

    textSize.invalidate();
    textOffset.invalidate();
    textRotate.invalidate();
    textPadding.invalidate();
    textAlignment.invalidate();
    textPitchAlignment.invalidate();

    textOpacity.invalidate();
    textColor.invalidate();
    haloColor.invalidate();
    haloWidth.invalidate();
    haloBlur.invalidate();

    invalidateLayoutCaches();
}

void Tiled2dMapVectorSymbolLabelObject::invalidateLayoutCaches() {
    pointLabelLayoutCache.invalidate();
    pointMapProjection.reset();
    lineLabelLayoutCache.invalidate();
}

int Tiled2dMapVectorSymbolLabelObject::getCharacterCount(){
    return characterCount;
}

void Tiled2dMapVectorSymbolLabelObject::setupProperties(VectorModificationWrapper<float> &textureCoordinates, VectorModificationWrapper<uint16_t> &styleIndices, int &countOffset, const double zoomIdentifier) {
    evaluateStyleProperties(zoomIdentifier);

    for(auto &i : splittedTextInfo) {
        if (i.glyphIndex < 0) continue;
        auto& d = fontResult->fontData->glyphs[i.glyphIndex];
        if(i.glyphIndex != spaceIndex) {
            textureCoordinates[(4 * countOffset) + 0] = d.uv.topLeft.x;
            textureCoordinates[(4 * countOffset) + 1] = d.uv.bottomRight.y;
            textureCoordinates[(4 * countOffset) + 2] = d.uv.bottomRight.x - d.uv.topLeft.x;
            textureCoordinates[(4 * countOffset) + 3] = d.uv.topLeft.y - d.uv.bottomLeft.y;

            styleIndices[countOffset] = styleIndex;
            countOffset += 1;
        }
    }
}

void Tiled2dMapVectorSymbolLabelObject::evaluateStyleProperties(const double zoomIdentifier) {
    auto roundedZoom = std::round(zoomIdentifier * 100.0) / 100.0;

    if (roundedZoom == lastZoomEvaluation && !isStyleStateDependant) {
        return;
    }

    const auto evalContext = EvaluationContext(roundedZoom, dpFactor, featureContext, stateManager);

    if(textOpacity.isReevaluationNeeded(evalContext)) {
        textOpacity = description->style.getTextOpacity(evalContext);
    }
    
    if (textOpacity.value == 0.0) {
        lastZoomEvaluation = roundedZoom;
        return;
    }

    if(textSize.isReevaluationNeeded(evalContext)) {
        textSize = description->style.getTextSize(evalContext);
    }

    if(textOffset.isReevaluationNeeded(evalContext)) {
        textOffset = description->style.getTextOffset(evalContext);
    }

    if(textAlignment.isReevaluationNeeded(evalContext)) {
        textAlignment = description->style.getTextRotationAlignment(evalContext);
    }

    if(textPitchAlignment.isReevaluationNeeded(evalContext)) {
        textPitchAlignment = description->style.getTextPitchAlignment(evalContext);
    }

    if(textRotate.isReevaluationNeeded(evalContext)) {
        textRotate = description->style.getTextRotate(evalContext);
    }

    if(textPadding.isReevaluationNeeded(evalContext)) {
        textPadding = description->style.getTextPadding(evalContext);
    }

    if(textColor.isReevaluationNeeded(evalContext)) {
        textColor = description->style.getTextColor(evalContext);
    }

    if(haloColor.isReevaluationNeeded(evalContext)) {
        haloColor = description->style.getTextHaloColor(evalContext);
    }

    auto textSizeReeval = textSize.isReevaluationNeeded(evalContext);
    if(haloWidth.isReevaluationNeeded(evalContext) || textSizeReeval) {
        haloWidth = description->style.getTextHaloWidth(evalContext, textSize);
    }

    if(haloBlur.isReevaluationNeeded(evalContext) || textSizeReeval) {
        haloBlur = description->style.getTextHaloBlur(evalContext, textSize);
    }

    lastZoomEvaluation = roundedZoom;
}


bool Tiled2dMapVectorSymbolLabelObject::usesMapPitchPointLabel(double zoomIdentifier) {
    if (!is3d || textSymbolPlacement != TextSymbolPlacement::POINT) return false;
    evaluateStyleProperties(zoomIdentifier);
    if (textPitchAlignment.value == SymbolAlignment::MAP) return true;
    if (textPitchAlignment.value == SymbolAlignment::VIEWPORT) return false;
    return textAlignment.value == SymbolAlignment::MAP;
}

void Tiled2dMapVectorSymbolLabelObject::updateProperties(VectorModificationWrapper<float> &positions, VectorModificationWrapper<float> &referencePositions, VectorModificationWrapper<float> &scales, VectorModificationWrapper<float> &rotations, VectorModificationWrapper<uint16_t> &styleIndices, VectorModificationWrapper<float> &alphas, VectorModificationWrapper<float> &styles, int &countOffset, const double zoomIdentifier, const double scaleFactor, const bool collides, const double rotation, const float alpha, const bool isCoordinateOwner, int64_t now, const Vec2I &viewportSize, const std::vector<float>& vpMatrix, const Vec3D& origin) {
    evaluateStyleProperties(zoomIdentifier);

    if (is3d && !std::isfinite(terrainElevation)) {
        for (int i = 0; i < characterCount; ++i) alphas[countOffset++] = 0.0f;
        isPlaced = false;
        isOpaque = false;
        boundingBoxViewportAligned.reset();
        boundingBoxCircles.reset();
        invalidateLayoutCaches();
        return;
    }

    float alphaFactor;
    if (!isCoordinateOwner) {
        alphaFactor = 0.0;
    } else if (collides || !(description->minZoom <= zoomIdentifier && description->maxZoom >= zoomIdentifier)) {
        alphaFactor = animationCoordinator->getTextAlpha(0.0, now);
    } else {
        float targetAlpha = textOpacity.value * alpha;
        alphaFactor = hasStatePresentation ? animationCoordinator->getTextAlpha(alpha, now) * textOpacity.value
                                           : animationCoordinator->getTextAlpha(targetAlpha, now);
    }

    alphaFactor *= stateAlpha;
    float colorAlpha = textColor.value.a * alphaFactor;

    union { uint32_t i; float f; } packedColorConverter{};
    packedColorConverter.i = ((uint8_t) round(textColor.value.r * 255) << 24)
                           | ((uint8_t) round(textColor.value.g * 255) << 16)
                           | ((uint8_t) round(textColor.value.b * 255) << 8)
                           | ((uint8_t) round(colorAlpha * 255)); // color RGBA
    styles[4 * styleIndex + 0] = packedColorConverter.f;
    packedColorConverter.i = ((uint8_t) round(haloColor.value.r * 255) << 24)
                  | ((uint8_t) round(haloColor.value.g * 255) << 16)
                  | ((uint8_t) round(haloColor.value.b * 255) << 8)
                  | ((uint8_t) round(haloColor.value.a * alphaFactor * 255)); // halo color RGBA
    styles[4 * styleIndex + 1] = packedColorConverter.f;
    styles[4 * styleIndex + 2] = haloWidth.value; // halo width
    styles[4 * styleIndex + 3] = haloBlur.value; // halo blur

    isOpaque = colorAlpha > 0.0;

    switch(textSymbolPlacement) {
        case TextSymbolPlacement::POINT: {
            updatePropertiesPoint(positions, referencePositions, scales, rotations, styleIndices, alphas, countOffset, alphaFactor, zoomIdentifier, scaleFactor, rotation, viewportSize, vpMatrix, origin);
            break;
        }
        case TextSymbolPlacement::LINE_CENTER:
        case TextSymbolPlacement::LINE: {
            if (rotationAlignment == SymbolAlignment::VIEWPORT) {
                updatePropertiesPoint(positions, referencePositions, scales, rotations, styleIndices, alphas, countOffset, alphaFactor, zoomIdentifier, scaleFactor, rotation, viewportSize, vpMatrix, origin);
            } else {
                setupCameraFor3D(vpMatrix, origin, viewportSize);
                auto rotatedFactor = updatePropertiesLine(positions, referencePositions, scales, rotations, alphas, countOffset, alphaFactor, zoomIdentifier, scaleFactor, rotation, viewportSize);

                if(rotatedFactor > 0.5 && lineGeometryCache) {
                    wasReversed = !wasReversed;
                    lineLabelLayoutCache.invalidate();
                    if(!is3d) {
                        currentReferencePointIndex = findReferencePointIndices();
                    }

                    countOffset -= characterCount;

                    setupCameraFor3D(vpMatrix, origin, viewportSize);

                    updatePropertiesLine(positions, referencePositions, scales, rotations, alphas, countOffset, alphaFactor, zoomIdentifier, scaleFactor, rotation, viewportSize);
                }
            }

            break;
        }
    }
}

void Tiled2dMapVectorSymbolLabelObject::updatePropertiesPoint(VectorModificationWrapper<float> &positions, VectorModificationWrapper<float> &referencePositions, VectorModificationWrapper<float> &scales, VectorModificationWrapper<float> &rotations, VectorModificationWrapper<uint16_t> &styleIndices, VectorModificationWrapper<float> &alphas, int &countOffset, float alphaFactor, const double zoomIdentifier, const double scaleFactor, const double rotation, const Vec2I &viewportSize, const std::vector<float>& vpMatrix, const Vec3D& origin) {

    const float fontSize = is3d ? textSize.value : (scaleFactor * textSize.value);
    // in 3d, viewport-aligned glyphs are laid out in screen space after the projection, which
    // does not rotate with the camera; the 2d camera-rotation compensation would tilt them
    const double referenceElevation = is3d ? sampleElevation(referencePoint.x, referencePoint.y) : 0.0;
    std::optional<MapPitchedLabelProjection::Projection> mapProjection;
    const bool requestedMapPitch = usesMapPitchPointLabel(zoomIdentifier);
    if (requestedMapPitch) {
        double sinX, cosX, sinY, cosY;
        lut::sincos(referencePoint.x, sinX, cosX);
        lut::sincos(referencePoint.y, sinY, cosY);
        const double r = 1.0 + referenceElevation;
        const Vec3D anchor(r * sinY * cosX, r * cosY, -r * sinY * sinX);
        mapProjection = MapPitchedLabelProjection::Projection::create(
            anchor, origin, vpMatrix, viewportSize, textAlignment.value != SymbolAlignment::MAP, textRotate.value);
    }
    if (requestedMapPitch && !mapProjection) {
        // A point behind the camera or at a degenerate horizon cannot form a
        // ground plane. Keep it hidden until a later camera projection succeeds.
        for (int i = 0; i < characterCount; ++i) {
            alphas[countOffset + i] = 0.0f;
        }
        countOffset += characterCount;
        isPlaced = false;
        boundingBoxViewportAligned = std::nullopt;
        boundingBoxCircles = std::nullopt;
        pointLabelLayoutCache.invalidate();
        pointMapProjection.reset();
        return;
    }
    pointMapProjection = mapProjection;
    const bool mapPitch = mapProjection.has_value();
    const float angle = mapPitch ? static_cast<float>(mapProjection->angleRadians() * 180.0 / M_PI)
                        : (textAlignment.value == SymbolAlignment::MAP) ? textRotate.value
                        : is3d ? textRotate.value : textRotate.value - rotation;

    Vec2D appliedTextOffset(0.0, 0.0);
    if (radialOffset != 0) {
        appliedTextOffset.x = radialOffset;
        appliedTextOffset.y = -radialOffset;
    } else {
        appliedTextOffset.x = textOffset.value.x;
        appliedTextOffset.y = textOffset.value.y;
    }

    if (pointLabelLayoutCache.matches(angle, fontSize, appliedTextOffset, textPadding.value, viewportSize,
                                      is3d, mapPitch, vpMatrix, origin)) {
        for (int i = 0; i < characterCount; ++i) {
            alphas[countOffset + i] = isPlaced ? alphaFactor : 0.0f;
        }
        countOffset += characterCount;
        return;
    }

    Vec2D boxMin(std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
    Vec2D boxMax(std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest());

    Vec2D centerPosBoxMin(std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
    Vec2D centerPosBoxMax(std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest());

    auto zero = Vec2D(0.0, 0.0);
    while(centerPositions.size() < characterCount) {
        centerPositions.push_back(zero);
    }

    auto pen = zero;

    Vec2D anchorOffset(0.0, 0.0);
    float yOffset = 0;

    pen.y -= fontSize * lineHeight * 0.25;

    int numberOfCharacters = 0;
    int lineEndIndicesIndex = 0;
    const auto &glyphs = fontResult->fontData->glyphs;

    for(const auto &i : splittedTextInfo) {
        if(i.glyphIndex >= 0) {
            assert(i.glyphIndex < fontResult->fontData->glyphs.size());
            const auto &d = glyphs[i.glyphIndex];

            auto scale = fontSize * i.scale;
            auto size = Vec2D(d.boundingBoxSize.x * scale, d.boundingBoxSize.y * scale);
            auto bearing = Vec2D(d.bearing.x * scale, d.bearing.y * scale);
            auto advance = Vec2D(d.advance.x * scale, d.advance.y * scale);

            if(i.glyphIndex != spaceIndex) {
                auto x = pen.x + bearing.x;
                auto y = pen.y - bearing.y;
                auto xw = x + size.x;
                auto yh = y + size.y;

                boxMin.x = boxMin.x < x ? boxMin.x : x;
                boxMax.x = boxMax.x > xw ? boxMax.x : xw;
                boxMin.y = boxMin.y < y ? boxMin.y : y;
                boxMax.y = boxMax.y > yh ? boxMax.y : yh;

                const Vec2D glyphSize = mapPitch ? size * mapProjection->worldUnitsPerPixel()
                                       : is3d ? (size / static_cast<double>(viewportSize.x)) * 2.0 : size;
                scales[2 * (countOffset + numberOfCharacters) + 0] = glyphSize.x;
                scales[2 * (countOffset + numberOfCharacters) + 1] = glyphSize.y;

                rotations[countOffset + numberOfCharacters] = mapPitch ? angle : -angle;
                styleIndices.setIfChanged(countOffset + numberOfCharacters,
                    styleIndex | (mapPitch ? MapPitchedLabelProjection::styleIndexFlag : 0));
                centerPositions[numberOfCharacters].x = (x + xw) * 0.5;
                centerPositions[numberOfCharacters].y = (y + yh) * 0.5;

                ++numberOfCharacters;
            }

            pen.x += advance.x * (1.0 + letterSpacing);

        } else if(i.glyphIndex == -1) {
            if (numberOfCharacters > 0) {
                lineEndIndices[lineEndIndicesIndex] = numberOfCharacters - 1;
                lineEndIndicesIndex++;
                assert((countOffset + numberOfCharacters-1)*2 < scales.size());
            }
            pen.x = 0.0;
            pen.y += fontSize * lineHeight;
        }
        else {
            assert(false);
        }
    }

    if (numberOfCharacters > 0) {
        lineEndIndices[lineEndIndicesIndex] = numberOfCharacters - 1;
        lineEndIndicesIndex++;
        assert((countOffset + numberOfCharacters-1)*2 < scales.size());
    }

    auto median = fontSize * medianLastBaseLine;

    const Vec2D size((boxMax.x - boxMin.x), (median - boxMin.y));

    if (numberOfCharacters > 0 && radialOffset == 0.0) {
        // Place the left edge of the text box (left bearing of the leftmost glyph) in the origin,
        // so the anchor handling below can align the box of width size.x.
        anchorOffset.x = -boxMin.x;
    }

    switch (textJustify) {
        case TextJustify::AUTO:
            // Should have been finalized to one of the below. Otherwise use default LEFT.
        case TextJustify::LEFT:
            //Nothing to do here
            break;
        case TextJustify::RIGHT:
        case TextJustify::CENTER: {
            size_t lineStart = 0;
            size_t centerPositionsSize = centerPositions.size();
            for (size_t i = 0; i < lineEndIndicesIndex; ++i) {
                auto lineEndIndex = lineEndIndices[i];
                if (lineStart >= centerPositionsSize || lineEndIndex >= centerPositionsSize) {
                    continue;
                }
                auto factor = textJustify == TextJustify::CENTER ? 2.0 : 1.0;
                const auto idx = 2 * (countOffset + lineEndIndex);
                assert(idx >= 0 && idx < scales.size());
                assert(lineStart < centerPositions.size());
                assert(lineEndIndex < centerPositions.size());
                // Point layout and justification are in pixels. Map-pitched glyph scales are stored
                // in tangent-plane units and 3D viewport-aligned ones in normalized units.
                const auto toPixels = [&](double scale) {
                    if (mapPitch) {
                        return scale / mapProjection->worldUnitsPerPixel();
                    }
                    return is3d ? scale * static_cast<double>(viewportSize.x) / 2.0 : scale;
                };
                const double firstGlyphWidth = toPixels(scales[2 * (countOffset + lineStart)]);
                const double lastGlyphWidth = toPixels(scales[idx]);
                double startFirst = centerPositions[lineStart].x - firstGlyphWidth * 0.5;
                double endLast = centerPositions[lineEndIndex].x + lastGlyphWidth * 0.5;
                double lineWidth = endLast - startFirst;
                // Move the line from its current start to its justified start inside [boxMin.x, boxMax.x].
                double delta = boxMin.x + (size.x - lineWidth) / factor - startFirst;

                for(size_t i = lineStart; i <= lineEndIndex; i++) {
                    centerPositions[i].x += delta;
                }

                lineStart = lineEndIndex + 1;
            }
            break;
        }
    }

    // TODO: currently only shifting to top right

    switch (textAnchor) {
        case Anchor::CENTER:
        case Anchor::TOP:
        case Anchor::BOTTOM:
            anchorOffset.x -= size.x / 2.0 - appliedTextOffset.x * fontSize;
            break;
        case Anchor::LEFT:
        case Anchor::TOP_LEFT:
        case Anchor::BOTTOM_LEFT:
            anchorOffset.x += appliedTextOffset.x * fontSize;
            break;
        case Anchor::RIGHT:
        case Anchor::TOP_RIGHT:
        case Anchor::BOTTOM_RIGHT:
            anchorOffset.x -= size.x - appliedTextOffset.x * fontSize;
            break;
        default:
            break;
    }

    switch (textAnchor) {
        case Anchor::CENTER:
        case Anchor::LEFT:
        case Anchor::RIGHT:
            anchorOffset.y = -size.y * 0.5;
            anchorOffset.y += appliedTextOffset.y * fontSize + yOffset;
            break;
        case Anchor::TOP:
        case Anchor::TOP_LEFT:
        case Anchor::TOP_RIGHT:
            anchorOffset.y += appliedTextOffset.y * fontSize + yOffset;
            break;
        case Anchor::BOTTOM:
        case Anchor::BOTTOM_LEFT:
        case Anchor::BOTTOM_RIGHT:
            if (radialOffset != 0.0) {
                anchorOffset.y -= (lineHeight - fontResult->fontData->info.lineHeight + 1.0 - appliedTextOffset.y) * fontSize;
            } else {
                anchorOffset.y = -1 * size.y;
                anchorOffset.y -= ((fontResult->fontData->info.lineHeight - fontResult->fontData->info.base) * lineHeight - appliedTextOffset.y) * fontSize + yOffset;
            }
            break;
        default:
            break;
    }

    Vec3D boundingBoxMin(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), referencePoint.z);
    Vec3D boundingBoxMax(std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), referencePoint.z);

    double sinAngle, cosAngle;
    lut::sincos(angle * M_PI / 180.0, sinAngle, cosAngle);
    Vec2D anchorOffsetRot = Vec2DHelper::rotate(anchorOffset, Vec2D(0, 0), sinAngle, cosAngle);

    // const auto dx = referencePoint.x + anchorOffset.x;
    // const auto dy = referencePoint.y + anchorOffset.y;
    const auto dxRot = referencePoint.x + anchorOffsetRot.x;
    const auto dyRot = referencePoint.y + anchorOffsetRot.y;

    assert(numberOfCharacters == characterCount);

    const int firstCharacterOffset = countOffset;
    bool projectedGlyphBehindCamera = false;
    float maxSymbolRadius = 0.0;
    for(int i=0; i<numberOfCharacters; ++i) {
        auto& cp = centerPositions[i];

        const double rX = cp.x * cosAngle - cp.y * sinAngle;
        const double rY = cp.x * sinAngle + cp.y * cosAngle;

        if (mapPitch) {
            const double worldUnitsPerPixel = mapProjection->worldUnitsPerPixel();
            const Vec2D center{
                (cp.x + anchorOffset.x) * worldUnitsPerPixel,
                (cp.y + anchorOffset.y) * worldUnitsPerPixel};
            const Vec2D glyphSize{
                scales[2 * countOffset + 0], scales[2 * countOffset + 1]};
            positions[2 * countOffset + 0] = center.x;
            positions[2 * countOffset + 1] = center.y;
            writePosition(referencePoint.x, referencePoint.y, countOffset, referencePositions, referenceElevation);
            const auto glyphBounds = mapProjection->glyphBounds(center, glyphSize);
            if (!glyphBounds) {
                projectedGlyphBehindCamera = true;
            } else {
                boundingBoxMin.x = std::min(boundingBoxMin.x, glyphBounds->minX);
                boundingBoxMax.x = std::max(boundingBoxMax.x, glyphBounds->maxX);
                boundingBoxMin.y = std::min(boundingBoxMin.y, glyphBounds->minY);
                boundingBoxMax.y = std::max(boundingBoxMax.y, glyphBounds->maxY);
            }
        } else {
            // The 3D billboard shader normalizes both glyph dimensions by viewport
            // width and applies the aspect ratio to Y. Convert each back to pixels.
            const float pixelScale = is3d ? 0.5 * viewportSize.x : 1.0;
            const float scaleXH = (scales[2 * countOffset + 0] / 2.0) * pixelScale;
            const float scaleYH = (scales[2 * countOffset + 1] / 2.0) * pixelScale;
            if (is3d) {
                positions[2 * countOffset + 0] = (rX + anchorOffsetRot.x) / viewportSize.x * 2;
                positions[2 * countOffset + 1] = -(rY + anchorOffsetRot.y) / viewportSize.y * 2;

                writePosition(referencePoint.x, referencePoint.y, countOffset, referencePositions, referenceElevation);
            } else {
                writePosition(rX + dxRot, rY + dyRot, countOffset, positions);
            }

            const float maxScale = std::max(scales[2 * countOffset + 0], scales[2 * countOffset + 1]) / 2.0f;
            maxSymbolRadius = (maxSymbolRadius > maxScale) ? maxSymbolRadius : maxScale;

            // Rotation applies to the quad as well as its centre. Use its rotated
            // corner extents in 3D so collision covers the pixels actually drawn.
            // 2D projection already counter-rotates the rectangle into screen space.
            const double halfWidth = is3d ? std::abs(cosAngle) * std::abs(scaleXH) + std::abs(sinAngle) * std::abs(scaleYH)
                                          : std::abs(scaleXH);
            const double halfHeight = is3d ? std::abs(sinAngle) * std::abs(scaleXH) + std::abs(cosAngle) * std::abs(scaleYH)
                                           : std::abs(scaleYH);
            const double glyphCenterX = (is3d ? anchorOffsetRot.x : dxRot) + rX;
            const double glyphCenterY = (is3d ? anchorOffsetRot.y : dyRot) + rY;
            boundingBoxMin.x = std::min(boundingBoxMin.x, glyphCenterX - halfWidth);
            boundingBoxMax.x = std::max(boundingBoxMax.x, glyphCenterX + halfWidth);
            boundingBoxMin.y = std::min(boundingBoxMin.y, glyphCenterY - halfHeight);
            boundingBoxMax.y = std::max(boundingBoxMax.y, glyphCenterY + halfHeight);
        }

        alphas[countOffset] = alphaFactor;

        countOffset += 1;
    }

    const float scaledTextPadding = is3d ? textPadding.value : scaleFactor * textPadding.value;

    // dimensions before rotation, with padding included
    dimensions.x = size.x + 2 * scaledTextPadding;
    dimensions.y = size.y + 2 * scaledTextPadding;

    if (!mapPitch) isPlaced = true;
    if (mapPitch) {
        const auto anchorScreen = mapProjection->screenPoint({0.0, 0.0});
        isPlaced = anchorScreen.has_value() && !projectedGlyphBehindCamera && numberOfCharacters > 0;
        if (isPlaced) {
            boundingBoxViewportAligned = CollisionRectD(
                referencePoint.x, referencePoint.y,
                boundingBoxMin.x - anchorScreen->x - scaledTextPadding,
                boundingBoxMin.y - anchorScreen->y - scaledTextPadding,
                boundingBoxMax.x - boundingBoxMin.x + 2 * scaledTextPadding,
                boundingBoxMax.y - boundingBoxMin.y + 2 * scaledTextPadding);
        } else {
            boundingBoxViewportAligned = std::nullopt;
            for (int i = firstCharacterOffset; i < countOffset; ++i) alphas[i] = 0.0f;
        }
        boundingBoxCircles = std::nullopt;
    } else if (rotationAlignment != SymbolAlignment::MAP) {
        boundingBoxViewportAligned = CollisionRectD(referencePoint.x, referencePoint.y, boundingBoxMin.x - scaledTextPadding,
                                                    boundingBoxMin.y - scaledTextPadding,
                                                    is3d ? boundingBoxMax.x - boundingBoxMin.x + 2 * scaledTextPadding : dimensions.x,
                                                    is3d ? boundingBoxMax.y - boundingBoxMin.y + 2 * scaledTextPadding : dimensions.y);
        boundingBoxCircles = std::nullopt;
    } else {
        if (!boundingBoxCircles.has_value()) {
            boundingBoxCircles.emplace();
        }
        auto &circles = *boundingBoxCircles;
        circles.clear();
        circles.reserve(centerPositions.size());

        const double distanceThreshold = (2.0 * maxSymbolRadius) * collisionDistanceBias;
        const double distanceThresholdSq = distanceThreshold * distanceThreshold;
        for (size_t i = 0; i < centerPositions.size(); i++) {
            const bool isFirstOrLast = i == 0 || i + 1 == centerPositions.size();
            if (!isFirstOrLast && Vec2DHelper::distanceSquared(centerPositions[i], centerPositions[i - 1]) <= distanceThresholdSq) {
                continue;
            }
            Vec2D newPos = Vec2DHelper::rotate(centerPositions[i], Vec2D(0, 0), sinAngle, cosAngle);
            newPos.x += dxRot;
            newPos.y += dyRot;
            circles.emplace_back(newPos.x, newPos.y, maxSymbolRadius + scaledTextPadding);
        }
        boundingBoxViewportAligned = std::nullopt;
    }

    pointLabelLayoutCache.angle = angle;
    pointLabelLayoutCache.fontSize = fontSize;
    pointLabelLayoutCache.textOffset = appliedTextOffset;
    pointLabelLayoutCache.textPadding = textPadding.value;
    pointLabelLayoutCache.viewportSize = viewportSize;
    pointLabelLayoutCache.mapPitch = mapPitch;
    pointLabelLayoutCache.vpMatrix = mapPitch ? vpMatrix : std::vector<float>{};
    pointLabelLayoutCache.origin = origin;
    pointLabelLayoutCache.valid = true;
}

void Tiled2dMapVectorSymbolLabelObject::setupCameraFor3D(const std::vector<float>& vpMatrix, const Vec3D& origin, const Vec2I& viewportSize) {
    if(!is3d || !lineGeometryCache || lineGeometryCache->empty()) { return; }

    lineGeometryCache->ensureScreenProjection3D(vpMatrix, origin, viewportSize);

    const auto &cc = Vec4D(cartesianReferencePoint.x - origin.x, cartesianReferencePoint.y - origin.y, cartesianReferencePoint.z - origin.z, 1.0);
    const auto &projected = Matrix::multiply(vpMatrix, cc);

    const double screenXDiffToCenter = projected.x * viewportSize.x / 2.0;
    const double screenYDiffToCenter = projected.y * viewportSize.y / 2.0;

    referencePointScreen = Vec3D(screenXDiffToCenter + viewportSize.x / 2.0,
                                 viewportSize.y / 2.0 - screenYDiffToCenter,
                                 0.0);
    currentReferencePointIndex = findReferencePointIndices();
}

double Tiled2dMapVectorSymbolLabelObject::updatePropertiesLine(VectorModificationWrapper<float> &positions, VectorModificationWrapper<float> &referencePositions, VectorModificationWrapper<float> &scales, VectorModificationWrapper<float> &rotations, VectorModificationWrapper<float> &alphas, int &countOffset, float alphaFactor, const double zoomIdentifier, const double scaleFactor, const double rotation, const Vec2I &viewportSize) {
    if(!lineGeometryCache) {
        countOffset += characterCount;
        return 0;
    }

    const float fontSize = scaleFactor * textSize.value;
    const float appliedTextOffsetY = textOffset.value.y;
    const float scaledTextPadding = is3d ? textPadding.value : scaleFactor * textPadding.value;

    if (!is3d && lineLabelLayoutCache.matches(fontSize, wasReversed, (float)rotation, appliedTextOffsetY, scaledTextPadding)) {
        for (int i = 0; i < characterCount; ++i) {
            alphas[countOffset + i] = alphaFactor;
        }
        countOffset += characterCount;
        return 0;
    }
    const double scaleCorrection = is3d ? (1.0 / scaleFactor) : 1.0;

    centerPositions.clear();
    centerPositions.reserve(characterCount);

    auto currentIndex = currentReferencePointIndex;

    const double size = unscaledLineAdvance * fontSize;
    const auto &glyphs = fontResult->fontData->glyphs;

    // updates currentIndex
    auto currentIndexPoint = pointForIndex(currentIndex, std::nullopt);

    switch (textAnchor) {
        case Anchor::TOP_LEFT:
        case Anchor::LEFT:
        case Anchor::BOTTOM_LEFT:
            indexAtDistance(currentIndex, currentIndexPoint, fontSize * scaleCorrection, currentIndex);
            break;
        case Anchor::TOP_RIGHT:
        case Anchor::RIGHT:
        case Anchor::BOTTOM_RIGHT:
            indexAtDistance(currentIndex, currentIndexPoint, -size * 1.0 * scaleCorrection, currentIndex);
            break;
        case Anchor::CENTER:
        case Anchor::TOP:
        case Anchor::BOTTOM:
            indexAtDistance(currentIndex, currentIndexPoint, -size * 0.5 * scaleCorrection, currentIndex);
            break;
    }
    
    auto yOffset = appliedTextOffsetY * fontSize;

    if (wasReversed) {
        yOffset *= -1;
    }

    double averageAngleS = 0.0;
    double averageAngleC = 0.0;

    int index = 0;
    double lastAngle = 0.0;
    double preLastAngle = 0.0;
    double lastAngleDiffs = 0.0;

    double lineCenteringParameter = -fontResult->fontData->info.base / fontResult->fontData->info.lineHeight;

    double maxSymbolRadius = 0.0;

    // Angle is taken from previous → next glyph positions.
    // Seed previous behind the start by ~half a glyph.
    auto previousIndex = currentIndex;
    auto startIndexPoint = pointForIndex(currentIndex, std::nullopt);
    indexAtDistance(currentIndex, startIndexPoint, -0.5 * fontSize * scaleCorrection, previousIndex);
    Vec2D previousAnglePoint = is3d ? screenPointAtIndex(previousIndex)
                                    : pointAtIndex(previousIndex, false);

    // If previous→next both lie on one segment, that segment's angle can be reused
    // for later glyphs whose samples stay on the same segment.
    int cachedSegmentIndex = -1;
    double cachedSinAngle = 0.0;
    double cachedCosAngle = 1.0;
    double cachedAngleDeg = 0.0;

    for(auto &i : splittedTextInfo) {
        if(i.glyphIndex < 0 || i.glyphIndex == spaceIndex) {
            // Space / line break: advance along the line and restart angle continuity.
            auto currentIndexPoint = pointForIndex(currentIndex, std::nullopt);
            const auto beforeSpace = currentIndex;
            indexAtDistance(currentIndex, currentIndexPoint, spaceAdvance * fontSize * i.scale * scaleCorrection, currentIndex);
            if (is3d && !lineGeometryCache->hasTerrainElevation(beforeSpace.index, currentIndex.index, wasReversed)) {
                centerPositions.clear();
                break;
            }
            previousIndex = currentIndex;
            previousAnglePoint = is3d ? pointForIndex(currentIndex, std::nullopt)
                                      : pointAtIndex(currentIndex, false);
            index = 0;
        } else {
            auto& d = glyphs[i.glyphIndex];
            auto charSize = Vec2D(d.boundingBoxSize.x * fontSize * i.scale, d.boundingBoxSize.y * fontSize * i.scale);
            auto bearing = Vec2D(d.bearing.x * fontSize * i.scale, d.bearing.y * fontSize * i.scale);
            auto advance = Vec2D(d.advance.x * fontSize * i.scale, d.advance.y * fontSize * i.scale);

            // Punkt auf Linie
            const auto glyphIndex = currentIndex;
            const auto &p = pointAtIndex(currentIndex, true);
            auto currentIndexPoint = pointForIndex(currentIndex, p);
            const auto currentAnglePoint = is3d ? currentIndexPoint : pointAtIndex(currentIndex, false);

            auto lastIndex = currentIndex;
            // Always advance to the next point; that gives the second angle sample.
            indexAtDistance(currentIndex, currentIndexPoint, advance.x * (1.0 + letterSpacing) * scaleCorrection, currentIndex);

            // if we are at the end, and we were at the end (lastIndex), then clear and skip
            if(currentIndex.index == (int)lineGeometryCache->vertexCount() - 1 && lastIndex.index == currentIndex.index && (lastIndex.percentage == currentIndex.percentage)) {
                centerPositions.clear();
                break;
            }

            if (is3d && !lineGeometryCache->hasTerrainElevation(previousIndex.index, currentIndex.index, wasReversed)) {
                centerPositions.clear();
                break;
            }

            double sinAngle;
            double cosAngle;
            double angleDeg;

            const bool sameSegment = previousIndex.index == currentIndex.index;
            if (sameSegment && cachedSegmentIndex == previousIndex.index) {
                sinAngle = cachedSinAngle;
                cosAngle = cachedCosAngle;
                angleDeg = cachedAngleDeg;
            } else {
                const auto nextAnglePoint = is3d ? pointForIndex(currentIndex, std::nullopt)
                                                 : pointAtIndex(currentIndex, false);

                double yAngle = (previousAnglePoint.y - nextAnglePoint.y);
                double xAngle = -(previousAnglePoint.x - nextAnglePoint.x);
                double sAngle = std::sqrt(xAngle*xAngle + yAngle*yAngle);

                double angleRad = atan2_approximation(yAngle, xAngle);
                angleDeg = angleRad * (180.0 / M_PI);

                sinAngle = yAngle / sAngle;
                cosAngle = xAngle / sAngle;

                if (sameSegment) {
                    cachedSegmentIndex = previousIndex.index;
                    cachedSinAngle = sinAngle;
                    cachedCosAngle = cosAngle;
                    cachedAngleDeg = angleDeg;
                }
            }

            previousIndex = glyphIndex;
            previousAnglePoint = currentAnglePoint;

            if(index > 0) {
                auto diff = fabs(lastAngle - angleDeg);
                auto min = std::min(360.0 - diff, diff);
                if(min + lastAngleDiffs > maxCharacterAngle) {
                    centerPositions.clear();
                    break;
                }
                lastAngleDiffs = 0.5 * lastAngleDiffs + min;
            }

            if(index > 1) {
                auto diff = fabs(preLastAngle - angleDeg);
                auto min = std::min(360.0 - diff, diff);
                if(min + lastAngleDiffs > maxCharacterAngle) {
                    centerPositions.clear();
                    break;
                }
            }

            preLastAngle = lastAngle;
            lastAngle = angleDeg;

            averageAngleS += sinAngle / numSymbols;
            averageAngleC += cosAngle / numSymbols;

            auto x = p.x + bearing.x;
            auto y = (is3d ? p.y + bearing.y : p.y - bearing.y) + yOffset;

            const double verticalDirection = is3d ? -1.0 : 1.0;
            const double normalizedVerticalDirection =
                charSize.y > 0.0 ? verticalDirection :
                charSize.y < 0.0 ? -verticalDirection : 0.0;
            const double lineCenteringOffset = lineCenteringParameter * fontSize;
            const auto dy = Vec2D(normalizedVerticalDirection * sinAngle * lineCenteringOffset,
                                  -normalizedVerticalDirection * cosAngle * lineCenteringOffset);

            const auto localCenter = Vec2D(x + charSize.x * 0.5,
                                           y + verticalDirection * charSize.y * 0.5);
            const auto centerPosition =
                Vec2DHelper::rotate(localCenter, p, sinAngle, cosAngle) - dy;

            const size_t centerPositionSize = centerPositions.size();

            if (is3d) {
                auto charScaled = Vec2D(d.boundingBoxSize.x * textSize.value * i.scale, d.boundingBoxSize.y * textSize.value * i.scale);
                scales[2 * (countOffset + centerPositionSize) + 0] = (charScaled.x / viewportSize.x) * 2.0;
                scales[2 * (countOffset + centerPositionSize) + 1] = (charScaled.y / viewportSize.x) * 2.0;

                maxSymbolRadius = std::max(maxSymbolRadius, std::max(charScaled.x * 0.5, charScaled.y * 0.5));

                rotations[countOffset + centerPositionSize] = angleDeg;

                alphas[countOffset + centerPositionSize] = alphaFactor;
            } else {
                scales[2 * (countOffset + centerPositionSize) + 0] = charSize.x;
                scales[2 * (countOffset + centerPositionSize) + 1] = charSize.y;

                maxSymbolRadius = std::max(maxSymbolRadius, std::max(charSize.x * 0.5, charSize.y * 0.5));

                rotations[countOffset + centerPositionSize] = -angleDeg;

                alphas[countOffset + centerPositionSize] = alphaFactor;
            }

            centerPositions.push_back(centerPosition);

            index += 1;
        }
    }

    std::vector<double> glyphElevations(centerPositions.size(), 0.0);
    if (is3d && terrainElevationReader && !centerPositions.empty()) {
        std::vector<Coord> coordinates;
        coordinates.reserve(centerPositions.size());
        for (const auto &point : centerPositions) {
            coordinates.emplace_back(CoordinateSystemIdentifiers::UnitSphere(), point.x, point.y, 1.0);
        }
        glyphElevations = terrainElevationReader->sample(coordinates);
        if (std::any_of(glyphElevations.begin(), glyphElevations.end(), [](double h) { return !std::isfinite(h); })) {
            centerPositions.clear();
        }
    }

    [[ maybe_unused ]] int countBefore = countOffset;
    if (!centerPositions.empty()) {
        assert(centerPositions.size() == characterCount);

        for (auto const &centerPosition: centerPositions) {
            if (is3d) {
                positions[(2 * countOffset) + 0] = 0;
                positions[(2 * countOffset) + 1] = 0;
                writePosition(centerPosition.x, centerPosition.y, countOffset, referencePositions,
                              glyphElevations[countOffset - countBefore] / 6378137.0);
            } else {
                writePosition(centerPosition.x, centerPosition.y, countOffset, positions);
            }

            countOffset += 1;
        }

        isPlaced = true;
    } else {
        for (int i = 0; i != characterCount; i++) {
            positions[(2 * countOffset) + 0] = 0;
            positions[(2 * countOffset) + 1] = 0;
            if (is3d) {
                referencePositions[positionSize * countOffset] = 0;
                referencePositions[positionSize * countOffset + 1] = 0;
                referencePositions[positionSize * countOffset + 2] = 0;
            }
            scales[2 * (countOffset) + 0] = 0;
            scales[2 * (countOffset) + 1] = 0;
            alphas[countOffset] = 0.0f;
            countOffset += 1;
        }

        isPlaced = false;
        boundingBoxCircles = std::nullopt;
    }

    assert(countOffset == countBefore + characterCount);

    if (!centerPositions.empty()) {
        if (!boundingBoxCircles.has_value()) {
            boundingBoxCircles.emplace();
        }
        auto &circles = *boundingBoxCircles;
        circles.clear();
        circles.reserve(centerPositions.size());

        const double distanceThreshold = (maxSymbolRadius * 2.0) * collisionDistanceBias;
        const double distanceThresholdSq = distanceThreshold * distanceThreshold;
        for (size_t i = 0; i < centerPositions.size(); i++) {
            const auto &cp = centerPositions[i];
            const bool isFirstOrLast = i == 0 || i + 1 == centerPositions.size();
            if (!isFirstOrLast && !is3d && Vec2DHelper::distanceSquared(cp, centerPositions[i-1]) <= distanceThresholdSq) {
                continue;
            }
            circles.emplace_back(cp.x, cp.y, maxSymbolRadius + scaledTextPadding);
        }
    } else {
        boundingBoxCircles = std::nullopt;
    }
    boundingBoxViewportAligned = std::nullopt;

    double diff = 0;
    if (!centerPositions.empty()) {
        double recompRotation = fmod(-rotation + 360.0, 360.0);
        double averageAngle = fmod(atan2_approximation(averageAngleS, averageAngleC) * 180.0 / M_PI + 360.0, 360.0);
        diff = std::min(std::min(std::abs(averageAngle - recompRotation),
                                 std::abs(averageAngle + 360.0 - recompRotation)),
                        std::abs(averageAngle - (recompRotation + 360.0)));
    }

    const bool needsFlip = diff > 95.0;
    if (!is3d && !needsFlip) {
        if (isPlaced) {
            lineLabelLayoutCache.fontSize = fontSize;
            lineLabelLayoutCache.rotation = (float)rotation;
            lineLabelLayoutCache.wasReversed = wasReversed;
            lineLabelLayoutCache.appliedTextOffsetY = appliedTextOffsetY;
            lineLabelLayoutCache.scaledTextPadding = scaledTextPadding;
            lineLabelLayoutCache.valid = true;
        } else {
            lineLabelLayoutCache.invalidate();
        }
    }

    return needsFlip ? 1.0 : 0.0; // flip with margin to prevent rapid flips
}

double Tiled2dMapVectorSymbolLabelObject::sampleElevation(double x, double y) const {
    if (!is3d || !terrainElevationReader) return 0.0;
    if (x == referencePoint.x && y == referencePoint.y) return terrainElevation;
    return terrainElevationReader->sample({Coord(CoordinateSystemIdentifiers::UnitSphere(), x, y, 1.0)})[0] / 6378137.0;
}

void Tiled2dMapVectorSymbolLabelObject::writePosition(const double x_, const double y_, const size_t offset, VectorModificationWrapper<float> &buffer, const double elevation) {
    const size_t baseIndex = positionSize * offset;
    if (is3d) {
        double sinX, cosX, sinY, cosY;
        lut::sincos(y_, sinY, cosY);
        lut::sincos(x_, sinX, cosX);

        // terrain height is baked in as a radial offset along the normal, mirroring the icon
        // anchor (Tiled2dMapVectorSymbolObject::writePosition) — collision already samples the
        // same CPU elevation grid, so the rendered anchor and the collision box stay in sync
        // without needing a per-frame GPU elevation lookup
        const double r = 1.0 + elevation;
        buffer[baseIndex]     = sinY * cosX * r - tileOrigin.x;
        buffer[baseIndex + 1] = cosY * r - tileOrigin.y;
        buffer[baseIndex + 2] = -sinY * sinX * r - tileOrigin.z;
    } else {
        buffer[baseIndex]     = x_ - tileOrigin.x;
        buffer[baseIndex + 1] = y_ - tileOrigin.y;
    }
}

void Tiled2dMapVectorSymbolLabelObject::setTerrainElevation(
    const std::shared_ptr<TerrainElevationReader> &reader, double elevation) {
    terrainElevationReader = is3d ? reader : nullptr;
    terrainElevation = terrainElevationReader ? elevation : 0.0;
    if (lineGeometryCache) {
        lineGeometryCache->setTerrainElevationReader(terrainElevationReader);
        if (is3d) {
            const auto &c = referencePoint;
            double sinX, cosX, sinY, cosY;
            lut::sincos(c.y, sinY, cosY);
            lut::sincos(c.x, sinX, cosX);
            const double r = c.z + (std::isfinite(terrainElevation) ? terrainElevation : 0.0);
            cartesianReferencePoint = Vec3D(r * sinY * cosX, r * cosY, -r * sinY * sinX);
        }
    }
    // Let newly known point anchors restore their icon on the same frame.
    if (textSymbolPlacement == TextSymbolPlacement::POINT) isPlaced = std::isfinite(terrainElevation);
    if (!std::isfinite(terrainElevation)) {
        isPlaced = false;
        isOpaque = false;
        boundingBoxViewportAligned.reset();
        boundingBoxCircles.reset();
    }
    invalidateLayoutCaches();
}
