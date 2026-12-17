/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "Tiled2dMapVersionedTileInfo.h"
#include "SymbolVectorLayerDescription.h"
#include "Value.h"
#include "SymbolInfo.h"
#include "MapInterface.h"
#include "Tiled2dMapVectorSymbolLabelObject.h"
#include "Actor.h"
#include "SpriteData.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "CollisionGrid.h"
#include "Vec3D.h"
#include "SymbolAnimationCoordinatorMap.h"
#include "VectorModificationWrapper.h"
#include "SymbolVectorLayerDescription.h"
#include "SpriteIconId.h"
#include "ResolvedSpriteIconId.h"
#include "SymbolStatePresentation.h"
#include "TerrainElevationAccess.h"
#include <unordered_map>

class Tiled2dMapVectorSymbolObject {
public:
    Tiled2dMapVectorSymbolObject(const std::weak_ptr<MapInterface> &mapInterface,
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
                                 const uint16_t styleIndex);

    ~Tiled2dMapVectorSymbolObject();

    void placedInCache();

    void removeFromCache();

    struct SymbolObjectInstanceCounts {
        int32_t icons, textCharacters, stretchedIcons;
    };

    const SymbolObjectInstanceCounts getInstanceCounts() const;

    void setupCustomIconInfo(RectI customUv);
    std::optional<ResolvedSpriteIconId> getUpdatedSpriteIconRef(const double zoomIdentifier, const std::unordered_map<SpriteIconId, ResolvedSpriteIconId> &spriteData);
    std::optional<ResolvedSpriteIconId> getSpriteIconRef() const;
    void resetLastIconProperties();
    void resetLastTextProperties();
    void updateIconProperties(VectorModificationWrapper<float> &positions, VectorModificationWrapper<float> &scales, VectorModificationWrapper<float> &rotations, VectorModificationWrapper<float> &alphas, VectorModificationWrapper<float> &offsets, VectorModificationWrapper<float> &textureCoordinates, uint32_t &countOffset, const double zoomIdentifier, const double scaleFactor, const double rotation, int64_t now, const Vec2I viewPortSize, const std::shared_ptr<TextureHolderInterface> spriteTexture, const std::vector<SpriteDesc> &spriteIconData);
    void updateStretchIconProperties(VectorModificationWrapper<float> &positions, VectorModificationWrapper<float> &scales, VectorModificationWrapper<float> &rotations, VectorModificationWrapper<float> &alphas, VectorModificationWrapper<float> &stretchInfos, VectorModificationWrapper<float> &textureCoordinates, uint32_t &countOffset, const double zoomIdentifier, const double scaleFactor, const double rotation, int64_t now, const Vec2I viewPortSize, const std::shared_ptr<TextureHolderInterface> spriteTexture, const std::vector<SpriteDesc> &spriteIconData);

    void setupTextProperties(VectorModificationWrapper<float> &textureCoordinates, VectorModificationWrapper<uint16_t> &styleIndices, int &countOffset, const double zoomIdentifier);
    void updateTextProperties(VectorModificationWrapper<float> &positions, VectorModificationWrapper<float> &referencePositions, VectorModificationWrapper<float> &scales, VectorModificationWrapper<float> &rotations, VectorModificationWrapper<uint16_t> &styleIndices, VectorModificationWrapper<float> &alphas, VectorModificationWrapper<float> &styles, int &countOffset, const double zoomIdentifier, const double scaleFactor, const double rotation, int64_t now, const Vec2I viewPortSize, const std::vector<float>& vpMatrix, const Vec3D& origin);

    std::shared_ptr<FontLoaderResult> getFont() {
        if (labelObject) {
            return labelObject->getFont();
        }
        return nullptr;
    }

    double symbolSortKey;
    size_t symbolTileIndex;

    std::optional<CollisionRectD> getViewportAlignedBoundingBox(double zoomIdentifier, bool considerSymbolSpacing, bool considerOverlapFlag);

    void fillMapAlignedBoundingCircles(std::vector<CollisionCircleD> &circles, double zoomIdentifier, bool considerSymbolSpacing, bool considerOverlapFlag);

    bool getIsOpaque();

    void setHideFromCollision(bool hide);

    void collisionDetection(const double zoomIdentifier, const double rotation, const double scaleFactor, std::shared_ptr<CollisionGrid> collisionGrid);

    std::optional<std::tuple<Coord, VectorLayerFeatureInfo>> onClickConfirmed(const CircleD &clickHitCircle, double zoomIdentifier, CollisionUtil::CollisionEnvironment &collisionEnvironment, const StringInterner &stringTable);

    void setAlpha(float alpha);

    SymbolStatePresentation getStatePresentation(double zoomIdentifier, const SpriteDesc &sprite, SymbolVectorStyle &style);
    void setStatePresentation(const std::optional<SymbolStatePresentation> &presentation);
    bool setStateHidden(bool hidden);
    void setStateManager(const std::shared_ptr<Tiled2dMapVectorStateManager> &state);
    Coord getCoordinate() const { return Coord(systemIdentifier, coordinate.x, coordinate.y, 0); }

    void updateLayerDescription(const std::shared_ptr<SymbolVectorLayerDescription> layerDescription, const UsedKeysCollection &usedKeys);

    void setTerrainElevation(const std::shared_ptr<TerrainElevationReader> &reader, double elevation);

    std::shared_ptr<SymbolAnimationCoordinator> animationCoordinator;

    bool isCoordinateOwner = false;
    bool isCached = false;

    const std::shared_ptr<FeatureContext> featureContext;

    bool hasCustomTexture;

    std::optional<size_t> customTexturePage;
    uint32_t customTextureOffset = 0;
    std::string stringIdentifier;

    Vec3D tileOrigin = Vec3D(0,0,0);

private:
    bool stateHidden = false;
    std::optional<SymbolStatePresentation> statePresentation;
    double lastZoomEvaluation = -1;
    bool lastEvaluationChangedProperties = false;

    void evaluateStyleProperties(const double zoomIdentifier, const std::unordered_map<SpriteIconId, ResolvedSpriteIconId> *spriteLookup);
    void resolveIconImage(const std::unordered_map<SpriteIconId, ResolvedSpriteIconId> &spriteLookup);

    void writePosition(const double x, const double y, const size_t offset, VectorModificationWrapper<float> &buffer,
                       const double elevation = 0.0);
    bool hasUnknownTerrainElevation() const;

    ::Vec2D getRenderCoordinates(Anchor iconAnchor, double rotation, double iconWidth, double iconHeight);

    std::shared_ptr<Tiled2dMapVectorLayerConfig> layerConfig;

    std::shared_ptr<Tiled2dMapVectorSymbolLabelObject> labelObject;

    std::shared_ptr<SymbolInfo> textInfo;

    bool isInteractable = false;

    const std::weak_ptr<MapInterface> mapInterface;

    std::shared_ptr<SymbolVectorLayerDescription> description;

    const ::Vec2D coordinate;
    double terrainElevation = 0.0;
    ::Vec2D renderCoordinate = Vec2D(0, 0);
    Vec2D initialRenderCoordinateVec = Vec2D(0, 0);

    SymbolObjectInstanceCounts instanceCounts = {0,0,0};

    Vec2D spriteSize = Vec2D(0.0, 0.0);
    Vec2D iconDrawScale = Vec2D(1.0, 1.0);

    RectD iconBoundingBoxViewportAligned;
    RectD stretchIconBoundingBoxViewportAligned;
    // The label updates before its fitted icon and supplies the same camera projection
    // used to place its viewport-aligned collision rectangle.
    std::vector<float> stretchIconVpMatrix;
    Vec3D stretchIconVpOrigin = Vec3D(0, 0, 0);
    Vec2I stretchIconProjectionViewportSize = Vec2I(0, 0);

    SymbolAlignment iconRotationAlignment = SymbolAlignment::AUTO;

    bool isStyleZoomDependant = true;
    bool isStyleStateDependant = true;

    // the following flags are all optional, if they are set to -1 it is not set
    double lastIconUpdateScaleFactor = -1;
    double lastIconUpdateRotation = -1;
    float lastIconUpdateAlpha = -1;
    Vec2I lastIconViewportSize = Vec2I(0, 0);

    double lastStretchIconUpdateScaleFactor = -1;
    double lastStretchIconUpdateRotation = -1;
    double lastStretchIconUpdateAlpha = -1;
    Vec2I lastStretchIconViewportSize = Vec2I(0, 0);

    double lastTextUpdateScaleFactor = -1;
    double lastTextUpdateRotation = -1;

    FeatureValueEvaluationResult<bool> textAllowOverlap = false;
    FeatureValueEvaluationResult<bool> iconAllowOverlap = false;

    double dpFactor = 1.0;
    float alpha = 1.0;
    bool isIconOpaque = true;
    bool isStretchIconOpaque = true;

    FeatureValueEvaluationResult<double> iconOpacity = 0.0;
    FeatureValueEvaluationResult<double> iconRotate = 0.0;
    FeatureValueEvaluationResult<double> iconSize = 0.0;
    FeatureValueEvaluationResult<SpriteIconId> iconImage = SpriteIconId{};
    std::optional<ResolvedSpriteIconId> iconImageResolved;
    // Number of sprites at last attempt to resolve iconImage. This is sufficient to identify changes to sprites, because we only _add_ sprites.
    std::optional<size_t> iconImageResolutionAttemptNumSprites;

    std::optional<ResolvedSpriteIconId> lastIconImageResolved;
    std::optional<uint32_t> lastIconOffset; // index of this symbol instance during last call to updateIconProperties
    std::vector<float> iconTextFitPadding;
    TextSymbolPlacement textSymbolPlacement;
    SymbolAlignment boundingBoxRotationAlignment = SymbolAlignment::AUTO;
    float iconPadding = 0;
    Anchor iconAnchor = Anchor::CENTER;
    
    FeatureValueEvaluationResult<Vec2F> iconOffset = Vec2F(0.0, 0.0);
    IconTextFit iconTextFit = IconTextFit::NONE;

    std::optional<RectI> customIconUv;

    size_t contentHash = 0;

    bool isPlaced();

    size_t crossTileIdentifier;

    std::shared_ptr<Tiled2dMapVectorStateManager> featureStateManager;
    
    bool is3d;
    int positionSize;

    int32_t systemIdentifier;

    const std::optional<double> angle;
};
