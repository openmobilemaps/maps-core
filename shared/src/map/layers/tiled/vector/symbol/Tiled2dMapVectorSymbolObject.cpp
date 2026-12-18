/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorSymbolObject.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "CoordinateConversionHelperInterface.h"
#include "CoordinateSystemIdentifiers.h"
#include "HashedTuple.h"
#include "DateHelper.h"
#include "Tiled2dMapSourceInterface.h"
#include "Tiled2dMapSource.h"
#include "Tiled2dMapVectorStyleParser.h"
#include "CollisionUtil.h"
#include "MapPitchedLabelProjection.h"
#include "Vec3DHelper.h"
#include "ExceptionLogger.h"
#include "MapCamera3dInterface.h"
#include "MapCamera3d.h"

#include "TrigonometryLUT.h"
#include <cmath>
#include <limits>

Tiled2dMapVectorSymbolObject::Tiled2dMapVectorSymbolObject(const std::weak_ptr<MapInterface> &mapInterface,
                                                           const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                                           const std::shared_ptr<FontLoaderResult> &fontResult,
                                                           const Tiled2dMapVersionedTileInfo &tileInfo,
                                                           const std::string &layerIdentifier,
                                                           const std::shared_ptr<SymbolVectorLayerDescription> &description,
                                                           const std::shared_ptr<FeatureContext> featureContext,
                                                           const std::vector<FormattedStringEntry> &text,
                                                           const std::string &fullText,
                                                           const ::Vec2D &coordinate,
                                                           const std::shared_ptr<SymbolLineGeometryCache> &lineGeometryCache,
                                                           const std::vector<std::string> &fontList,
                                                           const std::unordered_map<std::string, int> &glyphIndex,
                                                           const Anchor &textAnchor,
                                                           const std::optional<double> &angle,
                                                           const TextJustify &textJustify,
                                                           const TextSymbolPlacement &textSymbolPlacement,
                                                           const bool hideIcon,
                                                           std::shared_ptr<SymbolAnimationCoordinatorMap> animationCoordinatorMap,
                                                           const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager,
                                                           const UsedKeysCollection &usedKeys,
                                                           const size_t symbolTileIndex,
                                                           const bool hasCustomTexture,
                                                           const double dpFactor,
                                                           bool is3d,
                                                           const Vec3D &tileOrigin,
                                                           const uint16_t styleIndex) :
    description(description),
    layerConfig(layerConfig),
    coordinate(coordinate),
    mapInterface(mapInterface),
    featureContext(featureContext),
    iconBoundingBoxViewportAligned(0, 0, 0, 0),
    stretchIconBoundingBoxViewportAligned(0, 0, 0, 0),
    textSymbolPlacement(textSymbolPlacement),
    featureStateManager(featureStateManager),
    symbolTileIndex(symbolTileIndex),
    hasCustomTexture(hasCustomTexture),
    dpFactor(dpFactor),
    is3d(is3d),
    positionSize(is3d ? 3 : 2),
    tileOrigin(tileOrigin),
    angle(angle),
    systemIdentifier(tileInfo.tileInfo.bounds.topLeft.systemIdentifier) {
    auto strongMapInterface = mapInterface.lock();
    auto objectFactory = strongMapInterface ? strongMapInterface->getGraphicsObjectFactory() : nullptr;
    auto camera = strongMapInterface ? strongMapInterface->getCamera() : nullptr;
    auto converter = strongMapInterface ? strongMapInterface->getCoordinateConverterHelper() : nullptr;
    
    if (!objectFactory || !camera || !converter) {
        return;
    }
    
    const auto evalContext = EvaluationContext(tileInfo.tileInfo.zoomIdentifier, dpFactor, featureContext, featureStateManager);
    SpriteIconId iconId = description->style.getIconImage(evalContext).value;

    contentHash = std::hash<std::tuple<std::string, SpriteIconId, std::string>>()({layerIdentifier, iconId, fullText});
    
    const bool hasIcon = description->style.hasIconImagePotentially();

    renderCoordinate = Vec2DHelper::toVec(converter->convertToRenderSystem(Coord(systemIdentifier, coordinate.x, coordinate.y, 0.0)));
    initialRenderCoordinateVec = renderCoordinate;

    evaluateStyleProperties(tileInfo.tileInfo.zoomIdentifier, nullptr);

    iconRotationAlignment = description->style.getIconRotationAlignment(evalContext);

    stringIdentifier = std::to_string(featureContext->identifier);

    if (hasIcon && !hideIcon) {
        if (iconTextFit == IconTextFit::NONE) {
            instanceCounts.icons = 1;
        } else {
            instanceCounts.stretchedIcons = 1;
        }
    }

    isInteractable = description->isInteractable(evalContext);

    const bool hasText = !fullText.empty();
    const size_t contentHash = usedKeys.getHash(evalContext);

    crossTileIdentifier = std::hash<std::tuple<std::string, std::string, bool, size_t>>()(std::tuple<std::string, std::string, bool, size_t>(fullText, layerIdentifier, hasIcon, contentHash));
    double xTolerance = std::ceil(std::abs(tileInfo.tileInfo.bounds.bottomRight.x - tileInfo.tileInfo.bounds.topLeft.x) / 4096.0);
    double yTolerance = std::ceil(std::abs(tileInfo.tileInfo.bounds.bottomRight.y - tileInfo.tileInfo.bounds.topLeft.y) / 4096.0);

    animationCoordinator = animationCoordinatorMap->getOrAddAnimationController(
        crossTileIdentifier, coordinate, tileInfo.tileInfo.zoomIdentifier, xTolerance, yTolerance,
        description->style.getTransitionDuration(), description->style.getTransitionDelay(),
        description->style.getTransitionEasing());
    animationCoordinator->increaseUsage();
    if (!animationCoordinator->isOwned.test_and_set()) {
        isCoordinateOwner = true;
    }

    // only load the font if we actually need it
    if (hasText) {
        if (fontResult && fontResult->status == LoaderStatus::OK) {
            const auto textRadialOffset = description->style.getTextRadialOffset(evalContext);
            const auto letterSpacing = description->style.getTextLetterSpacing(evalContext);

            SymbolAlignment labelRotationAlignment = description->style.getTextRotationAlignment(evalContext).value;
            boundingBoxRotationAlignment = labelRotationAlignment;
            labelObject = std::make_shared<Tiled2dMapVectorSymbolLabelObject>(converter, featureContext, description, text, fullText,
                                                                              coordinate, lineGeometryCache, glyphIndex, textAnchor,
                                                                              textJustify, fontResult, textRadialOffset,
                                                                              description->style.getTextLineHeight(evalContext),
                                                                              letterSpacing,
                                                                              description->style.getTextMaxWidth(evalContext),
                                                                              description->style.getTextMaxAngle(evalContext),
                                                                              labelRotationAlignment, textSymbolPlacement,
                                                                              animationCoordinator, featureStateManager,
                                                                              dpFactor,
                                                                              is3d,
                                                                              tileOrigin,
                                                                              styleIndex,
                                                                              systemIdentifier);

            instanceCounts.textCharacters = labelObject->getCharacterCount();
        } else {
            // font could not be loaded
            std::string fontString;
            for (const auto &font: fontList) {
                fontString.append(font + ",");
            }
            if (!fontString.empty()) fontString.pop_back();
            ExceptionLogger::instance().logMessage("maps-core:Tiled2dMapVectorSymbolObject", 0, "font (" + fontString + ") could not be loaded");
            LogError << "font (" << fontString <<=") could not be loaded";
        }
    } else {
        boundingBoxRotationAlignment = iconRotationAlignment;
    }

    if (boundingBoxRotationAlignment == SymbolAlignment::AUTO) {
        if (textSymbolPlacement == TextSymbolPlacement::POINT) {
            boundingBoxRotationAlignment = SymbolAlignment::VIEWPORT;
        } else {
            boundingBoxRotationAlignment = SymbolAlignment::MAP;
        }
    }

    symbolSortKey = description->style.getSymbolSortKey(evalContext);

    isStyleStateDependant = usedKeys.isStateDependant();
}

Tiled2dMapVectorSymbolObject::~Tiled2dMapVectorSymbolObject() {
    if (animationCoordinator) {
        if (isCoordinateOwner) {
            animationCoordinator->isOwned.clear();
            isCoordinateOwner = false;
        }
        if (isCached) animationCoordinator->decreaseCache();
        animationCoordinator->decreaseUsage();
    }
}

void Tiled2dMapVectorSymbolObject::placedInCache() {
    if (animationCoordinator && !isCached) {
        isCached = true;
        if (isCoordinateOwner) {
            animationCoordinator->isOwned.clear();
            isCoordinateOwner = false;
        }
        animationCoordinator->increaseCache();
    }
}

void Tiled2dMapVectorSymbolObject::removeFromCache() {
    if (animationCoordinator && isCached) {
        isCached = false;
        animationCoordinator->decreaseCache();
    }
}

void Tiled2dMapVectorSymbolObject::updateLayerDescription(const std::shared_ptr<SymbolVectorLayerDescription> layerDescription,
                                                          const UsedKeysCollection &usedKeys) {
    this->description = layerDescription;
    if (labelObject) {
        labelObject->updateLayerDescription(layerDescription);
    }

    lastZoomEvaluation = -1;

    isStyleStateDependant = usedKeys.isStateDependant();

    lastIconUpdateScaleFactor = -1;
    lastIconUpdateRotation = -1;
    lastIconUpdateAlpha = -1;
    resetLastIconProperties();

    lastStretchIconUpdateScaleFactor = -1;
    lastStretchIconUpdateRotation = -1;
    lastStretchIconUpdateAlpha = -1;

    lastTextUpdateScaleFactor = -1;
    lastTextUpdateRotation = -1;

    textAllowOverlap.invalidate();
    iconAllowOverlap.invalidate();
    iconOpacity.invalidate();
    iconRotate.invalidate();
    iconSize.invalidate();
    iconImage.invalidate();
    iconOffset.invalidate();
}

void Tiled2dMapVectorSymbolObject::evaluateStyleProperties(const double zoomIdentifier, const std::unordered_map<SpriteIconId, ResolvedSpriteIconId> *spriteLookup) {

    if (!isStyleZoomDependant && lastZoomEvaluation == -1) {
        return;
    }

    auto roundedZoom = std::round(zoomIdentifier * 100.0) / 100.0;

    if (!isStyleStateDependant && roundedZoom == lastZoomEvaluation) {
        return;
    }
    
    const auto evalContext = EvaluationContext(roundedZoom, dpFactor, featureContext, featureStateManager);

    bool propertiesChanged = false;
    if (iconOpacity.isReevaluationNeeded(evalContext)) {
        const auto prevValue = iconOpacity.value;
        iconOpacity = description->style.getIconOpacity(evalContext);
        propertiesChanged |= (iconOpacity.value != prevValue);
    }

    if(textAllowOverlap.isReevaluationNeeded(evalContext)) {
        const auto prevValue = textAllowOverlap.value;
        textAllowOverlap = description->style.getTextAllowOverlap(evalContext);
        propertiesChanged |= (textAllowOverlap.value != prevValue);
    }

    if(iconAllowOverlap.isReevaluationNeeded(evalContext)) {
        const auto prevValue = iconAllowOverlap.value;
        iconAllowOverlap = description->style.getIconAllowOverlap(evalContext);
        propertiesChanged |= (iconAllowOverlap.value != prevValue);
    }

    if(iconImage.isReevaluationNeeded(evalContext)) {
        // Note: change in iconImage is tracked explicitly, dont set propertiesChanged here
        iconImage = description->style.getIconImage(evalContext);
        if(spriteLookup) {
            resolveIconImage(*spriteLookup);
        }
    }

    if(iconRotate.isReevaluationNeeded(evalContext)) {
        const auto prevValue = iconRotate.value;
        iconRotate = description->style.getIconRotate(evalContext);
        iconRotate.value *= -1;
        propertiesChanged |= (iconRotate.value != prevValue);
    }

    if(iconSize.isReevaluationNeeded(evalContext)) {
        const auto prevValue = iconSize.value;
        iconSize = description->style.getIconSize(evalContext);
        propertiesChanged |= (iconSize.value != prevValue);
    }

    if(iconOffset.isReevaluationNeeded(evalContext)) {
        const auto prevValue = iconOffset.value;
        iconOffset = description->style.getIconOffset(evalContext);
        propertiesChanged |= (iconOffset.value != prevValue);
    }

    const auto prevIconTextFit = iconTextFit;
    const auto prevIconPadding = iconPadding;
    iconTextFit = description->style.getIconTextFit(evalContext);
    iconPadding = description->style.getIconPadding(evalContext);
    propertiesChanged |= (iconTextFit != prevIconTextFit || iconPadding != prevIconPadding);

    if(description->style.symbolSortKeyNeedsRecomputation()) {
        const auto prevValue = symbolSortKey;
        symbolSortKey = description->style.getSymbolSortKey(evalContext);
        propertiesChanged |= (symbolSortKey != prevValue);
    }

    // only evaluate these properties once since they are expensive and should not change
    if (lastZoomEvaluation == -1) {
        iconTextFitPadding = description->style.getIconTextFitPadding(evalContext);
        iconAnchor = description->style.getIconAnchor(evalContext);
        propertiesChanged = true;
    }

    lastZoomEvaluation = roundedZoom;
    lastEvaluationChangedProperties = propertiesChanged;
}

void Tiled2dMapVectorSymbolObject::resolveIconImage(const std::unordered_map<SpriteIconId, ResolvedSpriteIconId> &spriteLookup) {
    auto it = spriteLookup.find(iconImage.value);
    if(it != spriteLookup.end()) {
        iconImageResolved = it->second;
    } else {
        iconImageResolved = std::nullopt;
        iconImageResolutionAttemptNumSprites = spriteLookup.size();
    }
}

const Tiled2dMapVectorSymbolObject::SymbolObjectInstanceCounts Tiled2dMapVectorSymbolObject::getInstanceCounts() const {
    return instanceCounts;
}

::Vec2D Tiled2dMapVectorSymbolObject::getRenderCoordinates(Anchor iconAnchor, double rotation, double iconWidth, double iconHeight) {
    Vec2D anchorOffset(0, 0);

    switch (statePresentation && statePresentation->hasIconGeometry ? Anchor::CENTER : iconAnchor) {
        case Anchor::CENTER:
            break;
        case Anchor::LEFT:
            anchorOffset.x -= iconWidth / 2.0;
            break;
        case Anchor::RIGHT:
            anchorOffset.x += iconWidth / 2.0;
            break;
        case Anchor::TOP:
            anchorOffset.y -= iconHeight / 2.0;
            break;
        case Anchor::BOTTOM:
            anchorOffset.y += iconHeight / 2.0;
            break;
        case Anchor::TOP_LEFT:
            anchorOffset.x -= iconWidth / 2.0;
            anchorOffset.y -= iconHeight / 2.0;
            break;
        case Anchor::TOP_RIGHT:
            anchorOffset.x += iconWidth / 2.0;
            anchorOffset.y -= iconHeight / 2.0;
            break;
        case Anchor::BOTTOM_LEFT:
            anchorOffset.x -= iconWidth / 2.0;
            anchorOffset.y += iconHeight / 2.0;
            break;
        case Anchor::BOTTOM_RIGHT:
            anchorOffset.x += iconWidth / 2.0;
            anchorOffset.y += iconHeight / 2.0;
            break;
        default:
            break;
    }

    auto c = initialRenderCoordinateVec - anchorOffset;
    auto rotated = Vec2DHelper::rotate(c, initialRenderCoordinateVec, rotation);

    return ::Vec2D(rotated.x, rotated.y);
}

void Tiled2dMapVectorSymbolObject::setupCustomIconInfo(RectI customUv) {
    customIconUv = customUv;
}

std::optional<ResolvedSpriteIconId> Tiled2dMapVectorSymbolObject::getUpdatedSpriteIconRef(const double zoomIdentifier, const std::unordered_map<SpriteIconId, ResolvedSpriteIconId> &spriteLookup) {
    if (instanceCounts.icons == 0 && instanceCounts.stretchedIcons == 0) {
        return std::nullopt;
    }
    if (isStyleZoomDependant ||isStyleStateDependant) {
        evaluateStyleProperties(zoomIdentifier, &spriteLookup);
    }
    if (!iconImageResolved && !iconImage.value.empty() && spriteLookup.size() != iconImageResolutionAttemptNumSprites) {
        resolveIconImage(spriteLookup);
    }
    return iconImageResolved;
}

std::optional<ResolvedSpriteIconId> Tiled2dMapVectorSymbolObject::getSpriteIconRef() const {
    return iconImageResolved;
}

void Tiled2dMapVectorSymbolObject::resetLastIconProperties() {
    lastIconOffset = std::nullopt;
    iconImageResolved = std::nullopt;
    iconImageResolutionAttemptNumSprites = std::nullopt;
}

void Tiled2dMapVectorSymbolObject::resetLastTextProperties() {
    lastTextUpdateScaleFactor = -1;
    lastTextUpdateRotation = -1;
    if (labelObject) {
        labelObject->invalidateLayoutCaches();
    }
}

void Tiled2dMapVectorSymbolObject::updateIconProperties(VectorModificationWrapper<float> &positions, VectorModificationWrapper<float> &scales, VectorModificationWrapper<float> &rotations, VectorModificationWrapper<float> &alphas, VectorModificationWrapper<float> &offsets, VectorModificationWrapper<float> &textureCoordinates, uint32_t &countOffset, const double zoomIdentifier, const double scaleFactor, const double rotation, int64_t now, const Vec2I viewPortSize, const std::shared_ptr<TextureHolderInterface> spriteTexture, const std::vector<SpriteDesc> &spriteIconData) {

    if (instanceCounts.icons == 0) {
        return;
    }
    if (!isCoordinateOwner) {
        if (!animationCoordinator->isOwned.test_and_set()) {
            isCoordinateOwner = true;

            lastIconUpdateScaleFactor = -1;
            lastStretchIconUpdateScaleFactor = -1;
            lastTextUpdateScaleFactor = -1;
        }
    }

    if (hasUnknownTerrainElevation()) {
        // Keep the instance slot but never submit an unknown radial position or a fading icon.
        writePosition(0, 0, countOffset, positions);
        alphas[countOffset] = 0.0f;
        iconBoundingBoxViewportAligned = RectD(0, 0, 0, 0);
        isIconOpaque = true;
        lastIconUpdateScaleFactor = -1;
        countOffset += instanceCounts.icons;
        return;
    }

    if (!lastEvaluationChangedProperties
        && lastIconOffset == countOffset
        && iconImageResolved == lastIconImageResolved
        && lastIconUpdateScaleFactor == scaleFactor 
        && lastIconUpdateRotation == rotation 
        && lastIconUpdateAlpha == alpha
        && lastIconViewportSize.x == viewPortSize.x
        && lastIconViewportSize.y == viewPortSize.y)
    {
        countOffset += instanceCounts.icons;
        return;
    }

    lastEvaluationChangedProperties = false;
    if (lastIconOffset != countOffset || iconImageResolved != lastIconImageResolved) {
        lastIconImageResolved = iconImageResolved;
        lastIconOffset = countOffset;

        const auto textureWidth = (double) spriteTexture->getImageWidth();
        const auto textureHeight = (double) spriteTexture->getImageHeight();
       
        int spriteX = 0;
        int spriteY = 0;
        int spriteWidth = textureWidth;
        int spriteHeight = textureHeight;
        double densityOffset = 1.0;
        bool spriteHasGutter = false;

        if (!hasCustomTexture) {
            if (!iconImageResolved) {
                LogError << "Unable to find sprite " <<= iconImage.value;
                writePosition(0, 0, countOffset, positions);
                countOffset += instanceCounts.icons;
                return;
            }
            const auto &spriteDesc = spriteIconData.at(iconImageResolved->icon);
            spriteX = spriteDesc.x;
            spriteY = spriteDesc.y;
            spriteWidth = spriteDesc.width;
            spriteHeight = spriteDesc.height;
            densityOffset = SpriteData::snappedIconDensity(dpFactor) / spriteDesc.pixelRatio;
            spriteHasGutter = spriteDesc.hasGutter;
        } else {
            spriteX = customIconUv->x;
            spriteY = customIconUv->y;
            spriteWidth = customIconUv->width;
            spriteHeight = customIconUv->height;
        }

        spriteSize.x = spriteWidth * densityOffset;
        spriteSize.y = spriteHeight * densityOffset;

        // Expand to the gutter texel centers for antialiasing without base-level neighbor bleed.
        // Retain the inset for flush-packed atlases.
        const bool hasAtlasGutter = spriteHasGutter
            && spriteWidth > 0 && spriteHeight > 0
            && spriteX >= 1 && spriteY >= 1
            && spriteX + spriteWidth + 1 <= textureWidth
            && spriteY + spriteHeight + 1 <= textureHeight;

        if (hasAtlasGutter) {
            textureCoordinates[4 * countOffset + 0] = (spriteX - 0.5) / textureWidth;
            textureCoordinates[4 * countOffset + 1] = (spriteY - 0.5) / textureHeight;
            textureCoordinates[4 * countOffset + 2] = (spriteWidth + 1.0) / textureWidth;
            textureCoordinates[4 * countOffset + 3] = (spriteHeight + 1.0) / textureHeight;
            iconDrawScale.x = (spriteWidth + 1.0) / spriteWidth;
            iconDrawScale.y = (spriteHeight + 1.0) / spriteHeight;
        } else {
            textureCoordinates[4 * countOffset + 0] = ((double) spriteX + 0.5) / textureWidth;
            textureCoordinates[4 * countOffset + 1] = ((double) spriteY + 0.5) / textureHeight;
            textureCoordinates[4 * countOffset + 2] = std::max(spriteWidth - 1, 0) / textureWidth;
            textureCoordinates[4 * countOffset + 3] = std::max(spriteHeight - 1, 0) / textureHeight;
            iconDrawScale.x = 1.0;
            iconDrawScale.y = 1.0;
        }
    }

    rotations[countOffset] = iconRotate.value;

    // The 3D icon shader already places the quad in screen space. Camera heading
    // only needs compensating for the rotated 2D map plane.
    if (iconRotationAlignment == SymbolAlignment::VIEWPORT ||
        (iconRotationAlignment == SymbolAlignment::AUTO && textSymbolPlacement == TextSymbolPlacement::POINT)) {
        if (!is3d) rotations[countOffset] += rotation;
    } else if ((textSymbolPlacement == TextSymbolPlacement::LINE || textSymbolPlacement == TextSymbolPlacement::LINE_CENTER) && angle) {
        if (labelObject && labelObject->wasReversed) {
            rotations[countOffset] += std::fmod(*angle + 180.0, 360.0);
        } else {
            rotations[countOffset] += *angle;
        }
    }

    const auto iconWidth = (statePresentation && statePresentation->hasIconGeometry ? statePresentation->width : spriteSize.x * iconSize.value) * (is3d ? 1.0 : scaleFactor);
    const auto iconHeight = (statePresentation && statePresentation->hasIconGeometry ? statePresentation->height : spriteSize.y * iconSize.value) * (is3d ? 1.0 : scaleFactor);
    // getIconOffset already applies dpFactor. Offsets are style pixels, scaled with
    // icon-size, not fractions of the sprite dimensions (which displaced shields).
    const double iconOffsetScale = iconSize.value * (is3d ? 1.0 : scaleFactor);
    const double iconOffsetX = statePresentation && statePresentation->hasIconGeometry ? statePresentation->offsetX * (is3d ? 1.0 : scaleFactor) : iconOffset.value.x * iconOffsetScale;
    const double iconOffsetY = statePresentation && statePresentation->hasIconGeometry ? statePresentation->offsetY * (is3d ? 1.0 : scaleFactor) : iconOffset.value.y * iconOffsetScale;

    const float scaledIconPadding = iconPadding * (is3d ? 1.0 : scaleFactor);

    scales[2 * countOffset] = iconWidth * iconDrawScale.x;
    scales[2 * countOffset + 1] = iconHeight * iconDrawScale.y;

    if (is3d) {
        scales[2 * countOffset] *= 2.0 / viewPortSize.x;
        scales[2 * countOffset + 1] *= 2.0 / viewPortSize.y;
    }

    if (is3d) {
        offsets[2 * countOffset] = 0;
        offsets[2 * countOffset + 1] = 0;

        switch (iconAnchor) {
            case Anchor::CENTER:
                offsets[2 * countOffset] = 0;
                offsets[2 * countOffset + 1] = 0;
                break;
            case Anchor::LEFT:
                offsets[2 * countOffset] = iconWidth * 1.0 / viewPortSize.x;
                offsets[2 * countOffset + 1] = 0;
                break;
            case Anchor::RIGHT:
                offsets[2 * countOffset] = -iconWidth * 1.0 / viewPortSize.x;
                offsets[2 * countOffset + 1] = 0;
                break;
            case Anchor::TOP:
                offsets[2 * countOffset] = 0;
                offsets[2 * countOffset + 1] = -iconHeight * 1.0 / viewPortSize.y;
                break;
            case Anchor::BOTTOM:
                offsets[2 * countOffset] = 0;
                offsets[2 * countOffset + 1] = iconHeight * 1.0 / viewPortSize.y;
                break;
            case Anchor::TOP_LEFT:
                offsets[2 * countOffset] = iconWidth * 1.0 / viewPortSize.x;
                offsets[2 * countOffset + 1] = -iconHeight * 1.0 / viewPortSize.y;
                break;
            case Anchor::TOP_RIGHT:
                offsets[2 * countOffset] = -iconWidth * 1.0 / viewPortSize.x;
                offsets[2 * countOffset + 1] = -iconHeight * 1.0 / viewPortSize.y;
                break;
            case Anchor::BOTTOM_LEFT:
                offsets[2 * countOffset] = iconWidth * 1.0 / viewPortSize.x;
                offsets[2 * countOffset + 1] = iconHeight * 1.0 / viewPortSize.y;
                break;
            case Anchor::BOTTOM_RIGHT:
                offsets[2 * countOffset] = -iconWidth * 1.0 / viewPortSize.x;
                offsets[2 * countOffset + 1] = iconHeight * 1.0 / viewPortSize.y;
                break;
            default:
                break;
        }

        offsets[2 * countOffset] += iconOffsetX * 2.0 / viewPortSize.x;
        // Style offsets use screen-down Y; clip-space Y points up.
        offsets[2 * countOffset + 1] -= iconOffsetY * 2.0 / viewPortSize.y;
        iconBoundingBoxViewportAligned.x = (-iconWidth * 0.5) - scaledIconPadding + offsets[2 * countOffset] * viewPortSize.x * 0.5;
        iconBoundingBoxViewportAligned.y = (-iconHeight * 0.5) - scaledIconPadding - offsets[2 * countOffset + 1] * viewPortSize.y * 0.5;
    } else {
        renderCoordinate = getRenderCoordinates(statePresentation && statePresentation->hasIconGeometry ? Anchor::CENTER : iconAnchor, -rotations[countOffset], iconWidth, iconHeight);
    }

    double x = renderCoordinate.x;
    double y = renderCoordinate.y;

    if(!is3d) {
        double a = -rotations[countOffset] * M_PI / 180.0;
        double sin, cos;
        lut::sincos(a, sin, cos);

        // add rotation offset
        x += iconOffsetX * cos - iconOffsetY * sin;
        y += iconOffsetX * sin + iconOffsetY * cos;
    }

    // Bake the terrain height into the icon anchor so it sits on the peak like the shader-raised label.
    writePosition(x, y, countOffset, positions, terrainElevation);

    if (is3d) {
        iconBoundingBoxViewportAligned.width = iconWidth;
        iconBoundingBoxViewportAligned.height = iconHeight;
    } else {
        iconBoundingBoxViewportAligned.x = (x - iconWidth * 0.5) - scaledIconPadding;
        iconBoundingBoxViewportAligned.y = (y - iconHeight * 0.5) - scaledIconPadding;
        iconBoundingBoxViewportAligned.width = iconWidth + 2.0 * scaledIconPadding;
        iconBoundingBoxViewportAligned.height = iconHeight + 2.0 * scaledIconPadding;
    }

    if (!isCoordinateOwner || (labelObject && !labelObject->isPlaced)) {
        alphas[countOffset] = 0.0;

        // if the label is not placed while a animation is running the animation triggers a endless invalidation of the map
        if (isCoordinateOwner && (labelObject && !labelObject->isPlaced) && animationCoordinator->isIconAnimating()) {
            animationCoordinator->stopIconAnimation();
        }
    } else if (!(description->minZoom <= zoomIdentifier && description->maxZoom >= zoomIdentifier)) {
        alphas[countOffset] = animationCoordinator->getIconAlpha(0.0, now);
    } else if (animationCoordinator->isColliding()) {
        alphas[countOffset] = animationCoordinator->getIconAlpha(0.0, now);
    } else {
        alphas[countOffset] = statePresentation ? animationCoordinator->getIconAlpha(alpha, now) * iconOpacity.value
                                                : animationCoordinator->getIconAlpha(iconOpacity.value * alpha, now);
    }

    if (stateHidden) {
        alphas[countOffset] = 0;
    } else if (statePresentation) {
        alphas[countOffset] *= statePresentation->iconAlpha;
    }
    isIconOpaque = alphas[countOffset] == 0;

    countOffset += instanceCounts.icons;

    if (!animationCoordinator->isIconAnimating()) {
        lastIconUpdateScaleFactor = scaleFactor;
        lastIconUpdateRotation = rotation;
        lastIconUpdateAlpha = alpha;
        lastIconViewportSize = viewPortSize;
    }
}

void Tiled2dMapVectorSymbolObject::writePosition(const double x_, const double y_, const size_t offset, VectorModificationWrapper<float> &buffer, const double elevation) {
    const size_t baseIndex = positionSize * offset;
    if (is3d) {
        double sinX, cosX, sinY, cosY;
        lut::sincos(y_, sinY, cosY);
        lut::sincos(x_, sinX, cosX);

        // Unlike text (raised per-frame in the vertex shader), the icon shader draws on the bare
        // unit sphere, so the terrain height is baked in here as a radial offset along the normal.
        const double r = 1.0 + elevation;
        buffer[baseIndex]     = sinY * cosX * r - tileOrigin.x;
        buffer[baseIndex + 1] = cosY * r - tileOrigin.y;
        buffer[baseIndex + 2] = -sinY * sinX * r - tileOrigin.z;
    } else {
        buffer[baseIndex]     = x_ - tileOrigin.x;
        buffer[baseIndex + 1] = y_ - tileOrigin.y;
    }
}

void Tiled2dMapVectorSymbolObject::updateStretchIconProperties(VectorModificationWrapper<float> &positions, VectorModificationWrapper<float> &scales, VectorModificationWrapper<float> &rotations, VectorModificationWrapper<float> &alphas, VectorModificationWrapper<float> &stretchInfos, VectorModificationWrapper<float> &textureCoordinates, uint32_t &countOffset, const double zoomIdentifier, const double scaleFactor, const double rotation, int64_t now, const Vec2I viewPortSize, const std::shared_ptr<TextureHolderInterface> spriteTexture, const std::vector<SpriteDesc> &spriteIconData) {

    if (instanceCounts.stretchedIcons == 0) {
        return;
    }
    if (!isCoordinateOwner) {
        if (!animationCoordinator->isOwned.test_and_set()) {
            isCoordinateOwner = true;

            lastIconUpdateScaleFactor = -1;
            lastStretchIconUpdateScaleFactor = -1;
            lastTextUpdateScaleFactor = -1;
        }
    }

    if (hasUnknownTerrainElevation()) {
        writePosition(0, 0, countOffset, positions);
        alphas[countOffset] = 0.0f;
        stretchIconBoundingBoxViewportAligned = RectD(0, 0, 0, 0);
        isStretchIconOpaque = true;
        lastStretchIconUpdateScaleFactor = -1;
        countOffset += instanceCounts.stretchedIcons;
        return;
    }

    if (!lastEvaluationChangedProperties
        && lastIconOffset == countOffset 
        && iconImageResolved == lastIconImageResolved
        && lastStretchIconUpdateScaleFactor == zoomIdentifier 
        && lastStretchIconUpdateRotation == rotation
        && lastStretchIconUpdateAlpha == alpha
        && lastStretchIconViewportSize.x == viewPortSize.x
        && lastStretchIconViewportSize.y == viewPortSize.y)
    {
        countOffset += instanceCounts.stretchedIcons;
        return;
    }

    lastEvaluationChangedProperties = false;
    if (lastIconOffset != countOffset || iconImageResolved != lastIconImageResolved) {
        lastIconImageResolved = iconImageResolved;
        lastIconOffset = countOffset;

        const auto textureWidth = (double) spriteTexture->getImageWidth();
        const auto textureHeight = (double) spriteTexture->getImageHeight();

        if (!iconImageResolved) {
            LogError << "Unable to find sprite " <<= iconImage.value;
            writePosition(0, 0, countOffset, positions);
            countOffset += instanceCounts.stretchedIcons;
            return;
        }

        const auto &spriteDesc = spriteIconData.at(iconImageResolved->icon);
        // Keep linear filtering inside this atlas entry instead of sampling its padding.
        textureCoordinates[4 * countOffset + 0] = ((double) spriteDesc.x + 0.5) / textureWidth;
        textureCoordinates[4 * countOffset + 1] = ((double) spriteDesc.y + 0.5) / textureHeight;
        textureCoordinates[4 * countOffset + 2] = std::max(spriteDesc.width - 1, 0) / textureWidth;
        textureCoordinates[4 * countOffset + 3] = std::max(spriteDesc.height - 1, 0) / textureHeight;
        if (is3d) {
            // 3D quad top vertices have v=0, while both stretch fragment shaders
            // invert v. Reverse the atlas range to keep the sprite upright.
            textureCoordinates[4 * countOffset + 1] += textureCoordinates[4 * countOffset + 3];
            textureCoordinates[4 * countOffset + 3] *= -1.0f;
        }
    }

    if (!isCoordinateOwner) {
        alphas[countOffset] = 0.0;
    } else if (animationCoordinator->isColliding() || !(description->minZoom <= zoomIdentifier && description->maxZoom >= zoomIdentifier) || !iconImageResolved) {
        alphas[countOffset] = animationCoordinator->getStretchIconAlpha(0.0, now);
    } else {
        alphas[countOffset] = statePresentation ? animationCoordinator->getStretchIconAlpha(alpha, now) * iconOpacity.value
                                                : animationCoordinator->getStretchIconAlpha(iconOpacity.value * alpha, now);
    }

    if (!animationCoordinator->isStretchIconAnimating()) {
        lastStretchIconUpdateScaleFactor = zoomIdentifier;
        lastStretchIconUpdateRotation = rotation;
        lastStretchIconUpdateAlpha = alpha;
        lastStretchIconViewportSize = viewPortSize;
    }

    alphas[countOffset] *= stateHidden ? 0 : statePresentation ? statePresentation->iconAlpha : 1;
    auto mapPitch = is3d && labelObject ? labelObject->getMapPitchProjection() : std::nullopt;
    if (is3d && labelObject && labelObject->usesMapPitchPointLabel(zoomIdentifier) &&
        (!mapPitch || !labelObject->isPlaced)) {
        alphas[countOffset] = 0.0f;
    }
    if (mapPitch) mapPitch->rotateBy(iconRotate.value * M_PI / 180.0);
    rotations[countOffset] = mapPitch
        ? static_cast<float>(mapPitch->angleRadians() * 180.0 / M_PI)
        : iconRotate.value;

    const bool viewportAligned = iconRotationAlignment == SymbolAlignment::VIEWPORT ||
        (iconRotationAlignment == SymbolAlignment::AUTO && textSymbolPlacement == TextSymbolPlacement::POINT);
    if (!mapPitch && (!is3d || !viewportAligned) &&
        lastIconUpdateRotation != rotation && iconRotationAlignment != SymbolAlignment::MAP) {
        rotations[countOffset] += rotation;
    }

    const auto &spriteDesc = spriteIconData.at(iconImageResolved->icon);
    const double densityOffset = dpFactor / spriteDesc.pixelRatio;

    // 3D stretch shaders take pixel dimensions and convert them to clip or
    // tangent-plane units below. The 2D path still uses map units here.
    const double layoutScale = is3d ? 1.0 : scaleFactor;
    auto spriteWidth = spriteDesc.width * densityOffset * layoutScale;
    auto spriteHeight = spriteDesc.height * densityOffset * layoutScale;

    // Keep fit padding/content-box geometry in the same scale space as the base icon.
    const float scale = spriteDesc.pixelRatio * densityOffset * layoutScale * iconSize.value;

    float topPadding = iconTextFitPadding[0] * scale;
    float rightPadding = iconTextFitPadding[1] * scale;
    float bottomPadding = iconTextFitPadding[2] * scale;
    float leftPadding = iconTextFitPadding[3] * scale;

    if (spriteDesc.content) {
        const auto &contentBox = *spriteDesc.content;
        leftPadding = contentBox[0] * scale;
        topPadding = contentBox[1] * scale;

        rightPadding = (spriteDesc.width - contentBox[2]) * scale;
        bottomPadding = (spriteDesc.height - contentBox[3]) * scale;
    }

    spriteWidth *= iconSize.value;
    spriteHeight *= iconSize.value;

    auto scaleX = 1.0;
    auto scaleY = 1.0;
    if (labelObject && spriteWidth > 0.0 && spriteHeight > 0.0) {
        const double textWidth = labelObject->dimensions.x + (leftPadding + rightPadding);
        const double textHeight = labelObject->dimensions.y + (topPadding + bottomPadding);
        scaleX = std::max(1.0, textWidth / spriteWidth);
        scaleY = std::max(1.0, textHeight / spriteHeight);
    }

    if (iconTextFit == IconTextFit::WIDTH || iconTextFit == IconTextFit::BOTH) {
        spriteWidth *= scaleX;
    }
    if (iconTextFit == IconTextFit::HEIGHT || iconTextFit == IconTextFit::BOTH) {
        spriteHeight *= scaleY;
    }

    // A negative X scale selects tangent-plane projection in the 3D stretch
    // shaders; the absolute sizes use the text's world-units-per-pixel scale.
    scales[2 * countOffset] = mapPitch ? -spriteWidth * mapPitch->worldUnitsPerPixel()
        : is3d ? spriteWidth * 2.0 / viewPortSize.x : spriteWidth;
    scales[2 * countOffset + 1] = mapPitch ? spriteHeight * mapPitch->worldUnitsPerPixel()
        : is3d ? spriteHeight * 2.0 / viewPortSize.y : spriteHeight;

    renderCoordinate = mapPitch ? initialRenderCoordinateVec
        : getRenderCoordinates(statePresentation && statePresentation->hasIconGeometry ? Anchor::CENTER : iconAnchor,
                               -rotations[countOffset], spriteWidth * (is3d ? scaleFactor : 1.0),
                               spriteHeight * (is3d ? scaleFactor : 1.0));
        
    Vec2D offset = Vec2D(0, 0);
    const auto& icOffset = iconOffset.value;

    switch (iconAnchor) {
        case Anchor::CENTER:
            offset = Vec2D((-icOffset.x) * layoutScale - leftPadding * 0.5 + rightPadding * 0.5, icOffset.y * layoutScale - topPadding * 0.5 + bottomPadding * 0.5);
            break;
        case Anchor::LEFT:
            offset = Vec2D((-icOffset.x) * layoutScale - leftPadding, icOffset.y * layoutScale - topPadding * 0.5 + bottomPadding * 0.5);
            break;
        case Anchor::RIGHT:
            offset = Vec2D((-icOffset.x) * layoutScale + rightPadding, icOffset.y * layoutScale - topPadding * 0.5 + bottomPadding * 0.5);
            break;
        case Anchor::TOP:
            offset = Vec2D((-icOffset.x) * layoutScale - leftPadding * 0.5 + rightPadding * 0.5, icOffset.y * layoutScale - topPadding);
            break;
        case Anchor::BOTTOM:
            offset = Vec2D((-icOffset.x) * layoutScale - leftPadding * 0.5 + rightPadding * 0.5, icOffset.y * layoutScale + bottomPadding);
            break;
        case Anchor::TOP_LEFT:
            offset = Vec2D((-icOffset.x) * layoutScale - leftPadding, icOffset.y * layoutScale - topPadding);
            break;
        case Anchor::TOP_RIGHT:
            offset = Vec2D((-icOffset.x) * layoutScale + rightPadding, icOffset.y * layoutScale - topPadding);
            break;
        case Anchor::BOTTOM_LEFT:
            offset = Vec2D((-icOffset.x) * layoutScale - leftPadding, icOffset.y * layoutScale + bottomPadding);
            break;
        case Anchor::BOTTOM_RIGHT:
            offset = Vec2D((-icOffset.x) * layoutScale + rightPadding, icOffset.y * layoutScale + bottomPadding);
            break;
        default:
            break;
    }
    
    if (mapPitch) {
        const auto centered = getRenderCoordinates(iconAnchor, 0.0, spriteWidth, spriteHeight);
        offset.x += centered.x - initialRenderCoordinateVec.x;
        offset.y += centered.y - initialRenderCoordinateVec.y;
        writePosition(renderCoordinate.x, renderCoordinate.y, countOffset, positions, terrainElevation);
        const size_t base = positionSize * countOffset;
        Vec3D anchor(positions[base] + tileOrigin.x, positions[base + 1] + tileOrigin.y,
                     positions[base + 2] + tileOrigin.z);
        const Vec3D normal = anchor * (1.0 / Vec3DHelper::length(anchor));
        Vec3D east = Vec3DHelper::crossProduct(Vec3D(0.0, 1.0, 0.0), normal);
        if (Vec3DHelper::length(east) < 1e-9) east = Vec3DHelper::crossProduct(Vec3D(0.0, 0.0, 1.0), normal);
        east = east * (1.0 / Vec3DHelper::length(east));
        const Vec3D south = Vec3DHelper::crossProduct(east, normal);
        const double units = mapPitch->worldUnitsPerPixel();
        const double angle = rotations[countOffset] * M_PI / 180.0;
        const double e = (std::cos(angle) * offset.x - std::sin(angle) * offset.y) * units;
        const double s = (std::sin(angle) * offset.x + std::cos(angle) * offset.y) * units;
        positions[base] += east.x * e + south.x * s;
        positions[base + 1] += east.y * e + south.y * s;
        positions[base + 2] += east.z * e + south.z * s;
    } else {
        offset = Vec2DHelper::rotate(offset, Vec2D(0, 0), -rotation);
        writePosition(renderCoordinate.x + offset.x * (is3d ? scaleFactor : 1.0),
                      renderCoordinate.y + offset.y * (is3d ? scaleFactor : 1.0),
                      countOffset, positions, terrainElevation);
    }

    const float scaledIconPadding = iconPadding * layoutScale;

    Vec2D origin(renderCoordinate.x + offset.x, renderCoordinate.y + offset.y);
    if (mapPitch) {
        const double units = mapPitch->worldUnitsPerPixel();
        const auto anchorScreen = mapPitch->screenPoint(Vec2D(0.0, 0.0));
        const auto bounds = mapPitch->glyphBounds(Vec2D(offset.x * units, offset.y * units),
            Vec2D((spriteWidth + 2.0 * scaledIconPadding) * units,
                  (spriteHeight + 2.0 * scaledIconPadding) * units));
        if (anchorScreen && bounds) {
            stretchIconBoundingBoxViewportAligned = RectD(
                bounds->minX - anchorScreen->x, bounds->minY - anchorScreen->y,
                bounds->maxX - bounds->minX, bounds->maxY - bounds->minY);
        } else {
            stretchIconBoundingBoxViewportAligned = RectD(0, 0, 0, 0);
            alphas[countOffset] = 0.0f;
        }
    } else {
        stretchIconBoundingBoxViewportAligned.x = (is3d ? offset.x : origin.x) - spriteWidth * 0.5 - scaledIconPadding;
        stretchIconBoundingBoxViewportAligned.y = (is3d ? offset.y : origin.y) - spriteHeight * 0.5 - scaledIconPadding;
        stretchIconBoundingBoxViewportAligned.width = spriteWidth + 2.0 * scaledIconPadding;
        stretchIconBoundingBoxViewportAligned.height = spriteHeight + 2.0 * scaledIconPadding;
    }
    isStretchIconOpaque = alphas[countOffset] == 0.0f;

    const int infoOffset = countOffset * 10;

    // TODO: maybe most of this can be done in setup?
    stretchInfos[infoOffset + 0] = scaleX;
    stretchInfos[infoOffset + 1] = scaleY;

    if (spriteDesc.stretchX.size() >= 1) {
        auto [begin, end] = spriteDesc.stretchX[0];
        stretchInfos[infoOffset + 2] = (begin / spriteDesc.width);
        stretchInfos[infoOffset + 3] = (end / spriteDesc.width);

        if (spriteDesc.stretchX.size() >= 2) {
            auto [begin1, end1] = spriteDesc.stretchX[1];
            stretchInfos[infoOffset + 4] = (begin1 / spriteDesc.width);
            stretchInfos[infoOffset + 5] = (end1 / spriteDesc.width);
        } else {
            stretchInfos[infoOffset + 4] = stretchInfos[infoOffset + 3];
            stretchInfos[infoOffset + 5] = stretchInfos[infoOffset + 3];
        }

        const float sumStretchedX = (stretchInfos[infoOffset + 3] - stretchInfos[infoOffset + 2]) + (stretchInfos[infoOffset + 5] - stretchInfos[infoOffset + 4]);
        const float sumUnstretchedX = 1.0f - sumStretchedX;
        const float scaleStretchX = (scaleX - sumUnstretchedX) / sumStretchedX;

        const float sX0 = stretchInfos[infoOffset + 2] / scaleX;
        const float eX0 = sX0 + scaleStretchX / scaleX * (stretchInfos[infoOffset + 3] - stretchInfos[infoOffset + 2]);
        const float sX1 = eX0 + (stretchInfos[infoOffset + 4] - stretchInfos[infoOffset + 3]) / scaleX;
        const float eX1 = sX1 + scaleStretchX / scaleX * (stretchInfos[infoOffset + 5] - stretchInfos[infoOffset + 4]);
        stretchInfos[infoOffset + 2] = sX0;
        stretchInfos[infoOffset + 3] = eX0;
        stretchInfos[infoOffset + 4] = sX1;
        stretchInfos[infoOffset + 5] = eX1;
    }

    if (spriteDesc.stretchY.size() >= 1) {
        auto [begin, end] = spriteDesc.stretchY[0];
        stretchInfos[infoOffset + 6] = (begin / spriteDesc.height);
        stretchInfos[infoOffset + 7] = (end / spriteDesc.height);

        if (spriteDesc.stretchY.size() >= 2) {
            auto [begin1, end1] = spriteDesc.stretchY[1];
            stretchInfos[infoOffset + 8] = (begin1 / spriteDesc.height);
            stretchInfos[infoOffset + 9] = (end1 / spriteDesc.height);
        } else {
            stretchInfos[infoOffset + 8] = stretchInfos[infoOffset + 7];
            stretchInfos[infoOffset + 9] = stretchInfos[infoOffset + 7];
        }

        const float sumStretchedY = (stretchInfos[infoOffset + 7] - stretchInfos[infoOffset + 6]) + (stretchInfos[infoOffset + 9] - stretchInfos[infoOffset + 8]);
        const float sumUnstretchedY = 1.0f - sumStretchedY;
        const float scaleStretchY = (scaleY - sumUnstretchedY) / sumStretchedY;

        const float sY0 = stretchInfos[infoOffset + 6] / scaleY;
        const float eY0 = sY0 + scaleStretchY / scaleY * (stretchInfos[infoOffset + 7] - stretchInfos[infoOffset + 6]);
        const float sY1 = eY0 + (stretchInfos[infoOffset + 8] - stretchInfos[infoOffset + 7]) / scaleY;
        const float eY1 = sY1 + scaleStretchY / scaleY * (stretchInfos[infoOffset + 9] - stretchInfos[infoOffset + 8]);
        stretchInfos[infoOffset + 6] = sY0;
        stretchInfos[infoOffset + 7] = eY0;
        stretchInfos[infoOffset + 8] = sY1;
        stretchInfos[infoOffset + 9] = eY1;
    }

    countOffset += instanceCounts.stretchedIcons;
}

void Tiled2dMapVectorSymbolObject::setupTextProperties(VectorModificationWrapper<float> &textureCoordinates, VectorModificationWrapper<uint16_t> &styleIndices, int &countOffset, const double zoomIdentifier) {
    if (instanceCounts.textCharacters ==  0 || !labelObject) {
        return;
    }

    labelObject->setupProperties(textureCoordinates, styleIndices, countOffset, zoomIdentifier);
}

void Tiled2dMapVectorSymbolObject::updateTextProperties(VectorModificationWrapper<float> &positions, VectorModificationWrapper<float> &referencePositions, VectorModificationWrapper<float> &scales, VectorModificationWrapper<float> &rotations, VectorModificationWrapper<uint16_t> &styleIndices, VectorModificationWrapper<float> &alphas, VectorModificationWrapper<float> &styles, int &countOffset, const double zoomIdentifier, const double scaleFactor, const double rotation, int64_t now, const Vec2I viewPortSize, const std::vector<float>& vpMatrix, const Vec3D& origin) {
    if (instanceCounts.textCharacters ==  0 || !labelObject) {
        return;
    }

    if (is3d && instanceCounts.stretchedIcons != 0 && iconAnchor != Anchor::CENTER &&
        !(statePresentation && statePresentation->hasIconGeometry) &&
        !labelObject->usesMapPitchPointLabel(zoomIdentifier)) {
        // Bounds are queried after the icon update, including on frames where the
        // label or icon geometry is cached but the camera projection has changed.
        stretchIconVpMatrix = vpMatrix;
        stretchIconVpOrigin = origin;
        stretchIconProjectionViewportSize = viewPortSize;
    } else {
        stretchIconVpMatrix.clear();
    }

    if (!isCoordinateOwner) {
        if (!animationCoordinator->isOwned.test_and_set()) {
            isCoordinateOwner = true;

            lastIconUpdateScaleFactor = -1;
            lastStretchIconUpdateScaleFactor = -1;
            lastTextUpdateScaleFactor = -1;
        }
    }

    if (hasUnknownTerrainElevation()) {
        for (int i = 0; i < instanceCounts.textCharacters; ++i) {
            alphas[countOffset + i] = 0.0f;
        }
        lastTextUpdateScaleFactor = -1;
        countOffset += instanceCounts.textCharacters;
        return;
    }

    if (lastTextUpdateScaleFactor == scaleFactor && lastTextUpdateRotation == rotation && !isStyleZoomDependant &&
        !labelObject->usesMapPitchPointLabel(zoomIdentifier)) {
        countOffset += instanceCounts.textCharacters;
        return;
    }

    labelObject->stateAlpha = stateHidden ? 0 : statePresentation ? statePresentation->textAlpha : 1;
    labelObject->hasStatePresentation = statePresentation.has_value();
    const bool wasLabelPlaced = labelObject->isPlaced;
    labelObject->updateProperties(positions, referencePositions, scales, rotations, styleIndices, alphas, styles, countOffset, zoomIdentifier, scaleFactor, animationCoordinator->isColliding(), rotation, alpha, isCoordinateOwner, now, viewPortSize, vpMatrix, origin);
    if (wasLabelPlaced != labelObject->isPlaced) lastIconUpdateScaleFactor = -1;

    if (!animationCoordinator->isTextAnimating()) {
        lastTextUpdateScaleFactor = scaleFactor;
        lastTextUpdateRotation = rotation;
    }

    lastStretchIconUpdateScaleFactor = -1;
}

std::optional<CollisionRectD> Tiled2dMapVectorSymbolObject::getViewportAlignedBoundingBox(double zoomIdentifier, bool considerSymbolSpacing, bool considerOverlapFlag) {
    if (hasUnknownTerrainElevation()) return std::nullopt;
    double minX = std::numeric_limits<double>::max(), maxX = std::numeric_limits<double>::lowest(), minY = std::numeric_limits<double>::max(), maxY = std::numeric_limits<double>::lowest();
    bool hasBox = false;

    double anchorX = renderCoordinate.x;
    double anchorY = renderCoordinate.y;

    // A 3D fitted icon moves its world-space quad for icon-anchor, while the
    // label remains at the original symbol coordinate. Express that movement
    // in screen pixels before combining their rectangles under one anchor.
    Vec2D stretchIconScreenOffset(0, 0);
    bool stretchIconProjectionFailed = false;
    if (is3d && labelObject && stretchIconVpMatrix.size() >= 16) {
        const auto project = [&](const Vec2D &point) -> std::optional<Vec2D> {
            double sinX, cosX, sinY, cosY;
            lut::sincos(point.x, sinX, cosX);
            lut::sincos(point.y, sinY, cosY);
            const double radius = 1.0 + terrainElevation;
            const Vec3D world(radius * sinY * cosX - stretchIconVpOrigin.x,
                              radius * cosY - stretchIconVpOrigin.y,
                              -radius * sinY * sinX - stretchIconVpOrigin.z);
            const auto clip = MapPitchedLabelProjection::project(stretchIconVpMatrix, world, 1.0);
            if (clip.w <= 0.0 || !std::isfinite(clip.w)) return std::nullopt;
            const Vec2D projected(clip.x / clip.w, clip.y / clip.w);
            if (!std::isfinite(projected.x) || !std::isfinite(projected.y)) return std::nullopt;
            return projected;
        };
        const auto original = project(initialRenderCoordinateVec);
        const auto shifted = project(renderCoordinate);
        if (original && shifted) {
            if (stretchIconProjectionViewportSize.x > 0 && stretchIconProjectionViewportSize.y > 0) {
                stretchIconScreenOffset.x = (shifted->x - original->x) * stretchIconProjectionViewportSize.x * 0.5;
                // CollisionRectD's Y offset is screen-down; projection Y is up.
                stretchIconScreenOffset.y = (original->y - shifted->y) * stretchIconProjectionViewportSize.y * 0.5;
                anchorX = initialRenderCoordinateVec.x;
                anchorY = initialRenderCoordinateVec.y;
            }
        } else {
            // A clipped icon cannot contribute a reliable common-anchor box;
            // retain any independently placed label rectangle.
            stretchIconProjectionFailed = true;
        }
    }

    if ((!considerOverlapFlag || !textAllowOverlap.value) && labelObject && labelObject->isPlaced && labelObject->boundingBoxViewportAligned.has_value()) {
        minX = std::min(minX, std::min(labelObject->boundingBoxViewportAligned->x, labelObject->boundingBoxViewportAligned->x + labelObject->boundingBoxViewportAligned->width));
        maxX = std::max(maxX, std::max(labelObject->boundingBoxViewportAligned->x, labelObject->boundingBoxViewportAligned->x + labelObject->boundingBoxViewportAligned->width));
        minY = std::min(minY, std::min(labelObject->boundingBoxViewportAligned->y, labelObject->boundingBoxViewportAligned->y + labelObject->boundingBoxViewportAligned->height));
        maxY = std::max(maxY, std::max(labelObject->boundingBoxViewportAligned->y, labelObject->boundingBoxViewportAligned->y + labelObject->boundingBoxViewportAligned->height));
        anchorX = labelObject->boundingBoxViewportAligned->anchorX;
        anchorY = labelObject->boundingBoxViewportAligned->anchorY;
        hasBox = true;
    }
    if ((!considerOverlapFlag || !iconAllowOverlap.value) && iconBoundingBoxViewportAligned.x != 0) {
        minX = std::min(minX, std::min(iconBoundingBoxViewportAligned.x, iconBoundingBoxViewportAligned.x + iconBoundingBoxViewportAligned.width));
        maxX = std::max(maxX, std::max(iconBoundingBoxViewportAligned.x, iconBoundingBoxViewportAligned.x + iconBoundingBoxViewportAligned.width));
        minY = std::min(minY, std::min(iconBoundingBoxViewportAligned.y, iconBoundingBoxViewportAligned.y + iconBoundingBoxViewportAligned.height));
        maxY = std::max(maxY, std::max(iconBoundingBoxViewportAligned.y, iconBoundingBoxViewportAligned.y + iconBoundingBoxViewportAligned.height));
        hasBox = true;
    }
    if ((!considerOverlapFlag || !iconAllowOverlap.value) && !stretchIconProjectionFailed &&
        stretchIconBoundingBoxViewportAligned.x != 0) {
        const double iconX = stretchIconBoundingBoxViewportAligned.x + stretchIconScreenOffset.x;
        const double iconY = stretchIconBoundingBoxViewportAligned.y + stretchIconScreenOffset.y;
        minX = std::min(minX, std::min(iconX, iconX + stretchIconBoundingBoxViewportAligned.width));
        maxX = std::max(maxX, std::max(iconX, iconX + stretchIconBoundingBoxViewportAligned.width));
        minY = std::min(minY, std::min(iconY, iconY + stretchIconBoundingBoxViewportAligned.height));
        maxY = std::max(maxY, std::max(iconY, iconY + stretchIconBoundingBoxViewportAligned.height));
        hasBox = true;
    }

    if (!hasBox) {
        return std::nullopt;
    }

    double symbolSpacingPx = 0;
    size_t contentHash = 0;
    if (considerSymbolSpacing) {
        const auto evalContext = EvaluationContext(zoomIdentifier, dpFactor, featureContext, featureStateManager);
        symbolSpacingPx = description->style.getSymbolSpacing(evalContext);
        contentHash = this->contentHash;
    }

    // Use the same sampled anchor height as the icon and point label.
    const double elevation = terrainElevation +
        (is3d && labelObject && labelObject->hasMapPitchGeometry() ? MapPitchedLabelProjection::normalLift : 0.0);

    return CollisionRectD(anchorX, anchorY, minX, minY, maxX - minX, maxY - minY, contentHash, symbolSpacingPx, elevation);
}

void Tiled2dMapVectorSymbolObject::fillMapAlignedBoundingCircles(std::vector<CollisionCircleD> &circles, double zoomIdentifier, bool considerSymbolSpacing, bool considerOverlapFlag) {
    circles.clear();
    if (hasUnknownTerrainElevation()) return;

    double symbolSpacingPx = 0;
    size_t contentHash = 0;
    if (considerSymbolSpacing) {
        const auto evalContext = EvaluationContext(zoomIdentifier, dpFactor, featureContext, featureStateManager);
        symbolSpacingPx = description->style.getSymbolSpacing(evalContext);
        contentHash = this->contentHash;
    }

    if ((!considerOverlapFlag || !textAllowOverlap.value) && labelObject && labelObject->isPlaced && labelObject->boundingBoxCircles.has_value()) {
        for (const auto &circle: *labelObject->boundingBoxCircles) {
            circles.emplace_back(circle.x, circle.y, circle.radius, contentHash, symbolSpacingPx);
        }
    }
    // in 3d, the circle collision space is the screen (see CollisionUtil::getProjectedCircle);
    // the icon boxes are anchor-relative offsets there, without the projected anchor position,
    // so they cannot participate in circle collision
    if (!is3d) {
        if ((!considerOverlapFlag || !iconAllowOverlap.value) && iconBoundingBoxViewportAligned.width != 0) {
            circles.emplace_back(iconBoundingBoxViewportAligned.x + 0.5 * iconBoundingBoxViewportAligned.width,
                                 iconBoundingBoxViewportAligned.y + 0.5 * iconBoundingBoxViewportAligned.height,
                                 iconBoundingBoxViewportAligned.width * 0.5, contentHash, symbolSpacingPx);
        }
        if ((!considerOverlapFlag || !iconAllowOverlap.value) && stretchIconBoundingBoxViewportAligned.width != 0) {
            circles.emplace_back(stretchIconBoundingBoxViewportAligned.x + 0.5 * stretchIconBoundingBoxViewportAligned.width,
                                 stretchIconBoundingBoxViewportAligned.y + 0.5 * stretchIconBoundingBoxViewportAligned.height,
                                 stretchIconBoundingBoxViewportAligned.width * 0.5, contentHash, symbolSpacingPx);
        }
    }
}

bool Tiled2dMapVectorSymbolObject::isPlaced() {
    if (hasUnknownTerrainElevation()) return false;
    if (labelObject && labelObject->isPlaced && (labelObject->boundingBoxViewportAligned.has_value() || labelObject->boundingBoxCircles.has_value())) {
        return true;
    }
    if (iconBoundingBoxViewportAligned.x != 0) {
        return true;
    }
    if (stretchIconBoundingBoxViewportAligned.x != 0) {
        return true;
    }
    return false;
}

void Tiled2dMapVectorSymbolObject::setHideFromCollision(bool hide) {
    if(animationCoordinator->setColliding(hide)) {
        lastIconUpdateScaleFactor = -1;
        lastStretchIconUpdateScaleFactor = -1;
        lastTextUpdateScaleFactor = -1;
    }
}

void Tiled2dMapVectorSymbolObject::collisionDetection(const double zoomIdentifier, const double rotation, const double scaleFactor, std::shared_ptr<CollisionGrid> collisionGrid) {

    if (stateHidden || !isCoordinateOwner) {
        return;
    }

    if (hasUnknownTerrainElevation()) {
        setHideFromCollision(true);
        return;
    }

    if (!(description->minZoom <= zoomIdentifier && description->maxZoom >= zoomIdentifier) || !getIsOpaque() || !isPlaced()) {
        // not visible
        setHideFromCollision(true);
        return;
    }

    auto visibleIn3d = true;
//    {
//        auto strongMapInterface = mapInterface.lock();
//        auto camera3d = strongMapInterface ? strongMapInterface->getCamera()->asMapCamera3d() : nullptr;
//        if(camera3d != nullptr) {
//            if (auto cam = std::dynamic_pointer_cast<MapCamera3d>(camera3d)) {
//                visibleIn3d = !cam->coordIsFarAwayFromFocusPoint(coordinate);
//            }
//        }
//    }

    if(!visibleIn3d) {
        // not visible
        setHideFromCollision(true);
        return;
    }

    // Globe, camera and depth visibility belong to the anchor, even when every component allows
    // overlap and therefore contributes no collision rectangle or circle.
    if (is3d && !collisionGrid->isAnchorVisible3d(
            renderCoordinate.x, renderCoordinate.y, terrainElevation)) {
        setHideFromCollision(true);
        return;
    }

    bool willCollide = true;
    bool outside = true;
    if (boundingBoxRotationAlignment == SymbolAlignment::VIEWPORT ||
        (labelObject && labelObject->hasMapPitchGeometry())) {
        std::optional<CollisionRectD> boundingRect = getViewportAlignedBoundingBox(zoomIdentifier, textSymbolPlacement != TextSymbolPlacement::POINT, true);
        // Collide, if no valid boundingRect
        if (boundingRect.has_value()) {
            auto check = collisionGrid->addAndCheckCollisionAlignedRect(*boundingRect);
            willCollide = check == 1;
            outside = check == 2;
        } else {
            willCollide = false;
            outside = false;
        }
    } else {
        auto &boundingCircles = collisionGrid->circleSubmissionBuffer;
        fillMapAlignedBoundingCircles(boundingCircles, zoomIdentifier, textSymbolPlacement != TextSymbolPlacement::POINT, true);
        // Collide, if no valid boundingCircles
        if (!boundingCircles.empty()) {
            auto check = collisionGrid->addAndCheckCollisionCircles(boundingCircles);
            willCollide = check == 1;
            outside = check == 2;
        } else {
            willCollide = false;
            outside = false;
        }
    }

    if (!outside) {
        setHideFromCollision(willCollide);
    }

}

std::optional<std::tuple<Coord, VectorLayerFeatureInfo>> Tiled2dMapVectorSymbolObject::onClickConfirmed(const CircleD &clickHitCircle, double zoomIdentifier, CollisionUtil::CollisionEnvironment &collisionEnvironment, const StringInterner &stringTable) {
    if (stateHidden || hasUnknownTerrainElevation() || alpha <= 0 || !isCoordinateOwner || !isInteractable || animationCoordinator->isColliding() ||
        zoomIdentifier < description->minZoom || zoomIdentifier > description->maxZoom ||
        (statePresentation && statePresentation->iconAlpha == 0 && statePresentation->textAlpha == 0)) {
        return std::nullopt;
    }

    if (boundingBoxRotationAlignment == SymbolAlignment::VIEWPORT ||
        (labelObject && labelObject->hasMapPitchGeometry())) {
        
        std::optional<CollisionRectD> boundingRect = getViewportAlignedBoundingBox(zoomIdentifier, false, false);
        if (boundingRect) {
            auto projectedRectangle = CollisionUtil::getProjectedRectangle(*boundingRect, collisionEnvironment);
            if (projectedRectangle && CollisionUtil::checkRectCircleCollision(RectD(projectedRectangle->x, projectedRectangle->y, projectedRectangle->width, projectedRectangle->height), clickHitCircle)) {
                return std::make_tuple(Coord(systemIdentifier, coordinate.x, coordinate.y, 0.0), featureContext->getFeatureInfo(stringTable));
            }
        }

    } else {
        const bool labelHit = labelObject && labelObject->isPlaced && labelObject->boundingBoxCircles.has_value() &&
                              CollisionUtil::checkProjectedCirclesCollision(*labelObject->boundingBoxCircles, clickHitCircle, collisionEnvironment);
        if (labelHit) {
            return std::make_tuple(Coord(systemIdentifier, coordinate.x, coordinate.y, 0.0), featureContext->getFeatureInfo(stringTable));
        }

        const bool iconHit = iconBoundingBoxViewportAligned.width != 0 && CollisionUtil::checkRectCircleCollision(iconBoundingBoxViewportAligned, clickHitCircle);
        if (iconHit) {
            return std::make_tuple(Coord(systemIdentifier, coordinate.x, coordinate.y, 0.0), featureContext->getFeatureInfo(stringTable));
        }

        const bool stretchIconHit = stretchIconBoundingBoxViewportAligned.width != 0 && CollisionUtil::checkRectCircleCollision(stretchIconBoundingBoxViewportAligned, clickHitCircle);
        if (stretchIconHit) {
            return std::make_tuple(Coord(systemIdentifier, coordinate.x, coordinate.y, 0.0), featureContext->getFeatureInfo(stringTable));
        }
    }

    return std::nullopt;
}

void Tiled2dMapVectorSymbolObject::setAlpha(float alpha) {
    this->alpha = alpha;
}

SymbolStatePresentation Tiled2dMapVectorSymbolObject::getStatePresentation(double zoomIdentifier, const SpriteDesc &sprite,
                                                                                     SymbolVectorStyle &style) {
    const EvaluationContext context(zoomIdentifier, dpFactor, featureContext, featureStateManager);
    SymbolStatePresentation result;
    result.hasIconGeometry = true;
    const double density = SpriteData::snappedIconDensity(dpFactor);
    result.width = sprite.width * density / sprite.pixelRatio * style.getIconSize(context).value;
    result.height = sprite.height * density / sprite.pixelRatio * style.getIconSize(context).value;
    const auto offset = style.getIconOffset(context).value;
    result.offsetX = offset.x * style.getIconSize(context).value;
    result.offsetY = offset.y * style.getIconSize(context).value;
    switch (style.getIconAnchor(context)) {
        case Anchor::LEFT: case Anchor::TOP_LEFT: case Anchor::BOTTOM_LEFT: result.offsetX += result.width * 0.5; break;
        case Anchor::RIGHT: case Anchor::TOP_RIGHT: case Anchor::BOTTOM_RIGHT: result.offsetX -= result.width * 0.5; break;
        default: break;
    }
    switch (style.getIconAnchor(context)) {
        case Anchor::TOP: case Anchor::TOP_LEFT: case Anchor::TOP_RIGHT: result.offsetY += result.height * 0.5; break;
        case Anchor::BOTTOM: case Anchor::BOTTOM_LEFT: case Anchor::BOTTOM_RIGHT: result.offsetY -= result.height * 0.5; break;
        default: break;
    }
    return result;
}

void Tiled2dMapVectorSymbolObject::setStateManager(const std::shared_ptr<Tiled2dMapVectorStateManager> &state) {
    if (featureStateManager == state) return;
    featureStateManager = state;
    if (labelObject) labelObject->setStateManager(state);
    updateLayerDescription(description, description->getUsedKeys());
}

void Tiled2dMapVectorSymbolObject::setStatePresentation(const std::optional<SymbolStatePresentation> &presentation) {
    statePresentation = presentation;
    lastStretchIconUpdateScaleFactor = -1;
    lastIconUpdateScaleFactor = -1;
    lastTextUpdateScaleFactor = -1;
}

bool Tiled2dMapVectorSymbolObject::setStateHidden(bool hidden) {
    if (stateHidden == hidden) return false;
    stateHidden = hidden;
    lastIconUpdateScaleFactor = -1;
    lastStretchIconUpdateScaleFactor = -1;
    lastTextUpdateScaleFactor = -1;
    return true;
}

bool Tiled2dMapVectorSymbolObject::hasUnknownTerrainElevation() const {
    return is3d && !std::isfinite(terrainElevation);
}

void Tiled2dMapVectorSymbolObject::setTerrainElevation(const std::shared_ptr<TerrainElevationReader> &reader, double elevation) {
    const double nextElevation = !is3d || !reader ? 0.0 :
        std::isfinite(elevation) ? elevation : std::numeric_limits<double>::quiet_NaN();
    if (labelObject) {
        labelObject->setTerrainElevation(reader, nextElevation);
    }
    terrainElevation = nextElevation;
    lastIconUpdateScaleFactor = -1;
    lastStretchIconUpdateScaleFactor = -1;
    lastTextUpdateScaleFactor = -1;
    if (hasUnknownTerrainElevation() && isCoordinateOwner) {
        setHideFromCollision(true);
    }
}

bool Tiled2dMapVectorSymbolObject::getIsOpaque() {
    return (!labelObject || labelObject->isOpaque) || isIconOpaque || isStretchIconOpaque;
}
