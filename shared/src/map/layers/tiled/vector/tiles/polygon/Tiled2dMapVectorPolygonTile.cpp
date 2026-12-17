/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorPolygonTile.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "RasterMaskRenderObject.h"
#include "RenderObject.h"
#include "MapCameraInterface.h"
#include "earcut.hpp"
#include "Logger.h"
#include "PolygonHelper.h"
#include "CoordinateSystemIdentifiers.h"
#include "Tiled2dMapVectorStyleParser.h"
#include "TessellationSettings.h"
#include "TileSphereSubdivision.h"

#include "TrigonometryLUT.h"

Tiled2dMapVectorPolygonTile::Tiled2dMapVectorPolygonTile(const std::weak_ptr<MapInterface> &mapInterface,
                                                         const std::weak_ptr<Tiled2dMapVectorLayer> &vectorLayer,
                                                         const Tiled2dMapVersionedTileInfo &tileInfo,
                                                         const WeakActor<Tiled2dMapVectorLayerTileCallbackInterface> &tileCallbackInterface,
                                                         const std::shared_ptr<PolygonVectorLayerDescription> &description,
                                                         const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                                         const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager)
        : Tiled2dMapVectorTile(mapInterface, vectorLayer, tileInfo, description, layerConfig, tileCallbackInterface, featureStateManager),
          usedKeys(std::move(description->getUsedKeys())), isStriped(description->style.isStripedPotentially()) {
    isStyleZoomDependant = usedKeys.containsUsedKey(ValueKeys::ZOOM);
    isStyleStateDependant = usedKeys.isStateDependant();
}

void Tiled2dMapVectorPolygonTile::updateVectorLayerDescription(const std::shared_ptr<VectorLayerDescription> &description,
                                                         const Tiled2dMapVectorTileDataVector &tileData) {
    Tiled2dMapVectorTile::updateVectorLayerDescription(description, tileData);
    auto newUsedKeys = description->getUsedKeys();
    bool usedKeysContainsNewUsedKeys = usedKeys.covers(newUsedKeys);
    isStyleZoomDependant = newUsedKeys.containsUsedKey(ValueKeys::ZOOM);
    isStyleStateDependant = newUsedKeys.isStateDependant();
    usedKeys = std::move(newUsedKeys);
    lastZoom = std::nullopt;
    lastAlpha = std::nullopt;

    if (usedKeysContainsNewUsedKeys) {
        auto selfActor = WeakActor(mailbox, shared_from_this()->weak_from_this());
        selfActor.message(MailboxExecutionEnvironment::graphics, MFN(&Tiled2dMapVectorPolygonTile::update));

        tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this()));
    } else {
        featureGroups.clear();
        styleHashToGroupMap.clear();
        hitDetectionPolygons.clear();
        toClear.insert(toClear.begin(), polygons.begin(), polygons.end());
        polygons.clear();
        shaders.clear();
        setVectorTileData(tileData);
    }
}

bool Tiled2dMapVectorPolygonTile::update() {
    if (shaders.empty()) {
        return false;
    }

    if (!toClear.empty()) {
        for (auto const &polygon: toClear) {
            polygon->getPolygonObject()->clear();
        }
        toClear.clear();
    }

    auto mapInterface = this->mapInterface.lock();
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!mapInterface || !camera) {
        return false;
    }

    double zoomIdentifier = layerConfig->getZoomIdentifier(camera->getZoom());
    if (!mapInterface->is3d()) {
        zoomIdentifier = std::max(zoomIdentifier, (double) tileInfo.tileInfo.zoomIdentifier);
    }

    auto polygonDescription = std::static_pointer_cast<PolygonVectorLayerDescription>(description);
    bool inZoomRange = polygonDescription->maxZoom >= zoomIdentifier && polygonDescription->minZoom <= zoomIdentifier;
    const bool rasterMaskVisibilityChanged = polygonDescription->isRasterMask && inZoomRange != isVisible;

    if (inZoomRange != isVisible) {
        isVisible = inZoomRange;
        for (auto const &object : renderObjects) {
            object->setHidden(!inZoomRange);
        }
    }

    if (!inZoomRange) {
        return rasterMaskVisibilityChanged;
    }

    if (lastZoom &&
        ((isStyleZoomDependant && *lastZoom == zoomIdentifier) || !isStyleZoomDependant) &&
        lastAlpha == alpha &&
        !isStyleStateDependant) {
        return rasterMaskVisibilityChanged;
    }
    lastZoom = zoomIdentifier;
    lastAlpha = alpha;

    translucentFill = false;
    const bool fadesStripes = isStriped && polygonDescription->style.hasFadeInPattern();
    size_t numStyleGroups = featureGroups.size();
    for (int styleGroupId = 0; styleGroupId < numStyleGroups; styleGroupId++) {
        std::vector<float> shaderStyles;
        shaderStyles.reserve(featureGroups.at(styleGroupId).size() * 8);
        for (auto const &[hash, feature]: featureGroups.at(styleGroupId)) {
            const auto& ec = EvaluationContext(zoomIdentifier, dpFactor, feature, featureStateManager);
            const auto& color = polygonDescription->style.getFillColor(ec);
            const auto& opacity = polygonDescription->style.getFillOpacity(ec);
            shaderStyles.push_back(color.r);
            shaderStyles.push_back(color.g);
            shaderStyles.push_back(color.b);
            shaderStyles.push_back(color.a);
            const auto fillOpacity = opacity * alpha;
            shaderStyles.push_back(fillOpacity);
            const auto fillAlpha = color.a * fillOpacity;
            translucentFill |= polygonDescription->singleCoverage &&
                fillAlpha > 0.0 && (fillAlpha < 1.0 || fadesStripes);
            if (isStriped) {
                const auto stripeWidth = polygonDescription->style.getStripeWidth(ec);
                shaderStyles.push_back(stripeWidth[0]);
                shaderStyles.push_back(stripeWidth[1]);
                shaderStyles.push_back(polygonDescription->style.hasFadeInPattern() ? 1.0f : 0.0f);
            } else {
#ifndef __APPLE__
                shaderStyles.insert(shaderStyles.end(), {0.0f, 0.0f, 0.0f});
#endif
            }
        }

#ifndef __APPLE__
        int32_t numAttributesPerStyle = 8;
#else
        int32_t numAttributesPerStyle = isStriped ? 8 : 5;
#endif
        auto s = SharedBytes((int64_t)shaderStyles.data(), (int32_t)featureGroups.at(styleGroupId).size(), numAttributesPerStyle * (int32_t)sizeof(float));
        shaders[styleGroupId]->setStyles(s);
    }

    return rasterMaskVisibilityChanged;
}

void Tiled2dMapVectorPolygonTile::clear() {
    for (auto const &polygon: polygons) {
        polygon->getPolygonObject()->clear();
    }
}

void Tiled2dMapVectorPolygonTile::setup() {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }
    const auto &context = mapInterface->getRenderingContext();
    for (auto const &polygon: polygons) {
        if (!polygon->getPolygonObject()->isReady()) polygon->getPolygonObject()->setup(context);
    }

    auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
    tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);

}

void Tiled2dMapVectorPolygonTile::pause() {
    for (auto const &polygon: polygons) {
        if (polygon->getPolygonObject()->isReady()) polygon->getPolygonObject()->pause();
    }
}

void Tiled2dMapVectorPolygonTile::resume() {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }
    const auto &context = mapInterface->getRenderingContext();
    for (auto const &polygon: polygons) {
        if (!polygon->getPolygonObject()->isReady()) polygon->getPolygonObject()->resume(context);
    }

    auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
    tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
}

void Tiled2dMapVectorPolygonTile::setVectorTileData(const Tiled2dMapVectorTileDataVector &tileData) {
    auto mapInterface = this->mapInterface.lock();
    const auto &shaderFactory = mapInterface ? mapInterface->getShaderFactory() : nullptr;
    if (!shaderFactory) {
        return;
    }

    bool is3d = mapInterface->is3d();
    auto strongVectorLayer = vectorLayer.lock();
    const bool hasElevation = is3d && strongVectorLayer && strongVectorLayer->getElevationProvider() != nullptr;

    meshSegments = 1 << (hasElevation ? DISPLACED_POLYGON_SUBDIVISION_FACTOR : POLYGON_SUBDIVISION_FACTOR);

    const auto indicesLimit = is3d ? std::numeric_limits<uint16_t>::max() / 2 : std::numeric_limits<uint16_t>::max();

    if (!tileData->empty()) {

        auto convertedTileBounds = mapInterface->getCoordinateConverterHelper()->convertRectToRenderSystem(tileInfo.tileInfo.bounds);
        // Undisplaced polygons only need the subdivision for the curvature of their tile.
        const double tileAngle = std::abs(convertedTileBounds.bottomRight.x - convertedTileBounds.topLeft.x);
        const int32_t subdivisionFactor = hasElevation ? DISPLACED_POLYGON_SUBDIVISION_FACTOR
                                                       : tileSphereSubdivisionFactor(mapInterface, layerConfig, tileInfo.tileInfo,
                                                                                     POLYGON_SUBDIVISION_FACTOR);
        double cx = (convertedTileBounds.bottomRight.x + convertedTileBounds.topLeft.x) / 2.0;
        double cy = (convertedTileBounds.bottomRight.y + convertedTileBounds.topLeft.y) / 2.0;
        double rx = is3d ? 1.0 * sin(cy) * cos(cx) : cx;
        double ry = is3d ? 1.0 * cos(cy) : cy;
        double rz = is3d ? -1.0 * sin(cy) * sin(cx) : 0.0;
        auto origin = Vec3D(rx, ry, rz);

        bool anyInteractable = false;

        std::vector<std::vector<ObjectDescriptions>> styleGroupNewPolygonsVector;
        std::unordered_map<int, int32_t> styleIndicesOffsets;

        std::unordered_map<size_t, bool> filterCache;

        for (auto featureIt = tileData->begin(); featureIt != tileData->end(); featureIt++) {

            const auto [featureContext, geometryHandler] = *featureIt;

            if (featureContext->geomType != vtzero::GeomType::POLYGON) { continue; }

            EvaluationContext evalContext = EvaluationContext(tileInfo.tileInfo.zoomIdentifier, dpFactor, featureContext, featureStateManager);

            bool inside = true;

            if (description->filter) {
                if (featureContext->hasCustomId) {
                    // Every ID is unique → no cache possible
                    inside = description->filter->evaluateOr(evalContext, false);
                } else {
                    auto hash = featureContext->identifier;
                    auto it = filterCache.find(hash);
                    if (it != filterCache.end()) {
                        inside = it->second;
                    } else {
                        inside = description->filter->evaluateOr(evalContext, false);
                        filterCache[hash] = inside;
                    }
                }
            }

            if (inside) {

                int styleIndex = -1;
                int styleGroupIndex = -1;

                {
                    auto hash = usedKeys.getHash(evalContext);

                    auto indexPair = styleHashToGroupMap.find(hash);
                    if (indexPair != styleHashToGroupMap.end()) {
                        styleGroupIndex = indexPair->second.first;
                        styleIndex = indexPair->second.second;
                    }

                    if (styleIndex == -1) {
                        if (!featureGroups.empty() && featureGroups.back().size() < maxStylesPerGroup) {
                            styleGroupIndex = (int) featureGroups.size() - 1;
                            styleIndex = (int) featureGroups.back().size();
                            featureGroups[styleGroupIndex].emplace_back(hash, featureContext);
                        } else {
                            styleGroupIndex = (int) featureGroups.size();
                            styleIndex = 0;
                            auto shader = shaderFactory->createPolygonGroupShader(isStriped, is3d);
                            auto polygonDescription = std::static_pointer_cast<PolygonVectorLayerDescription>(description);
                            shader->asShaderProgramInterface()->setBlendMode(polygonDescription->style.getBlendMode(EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager)));
                            shaders.push_back(shader);
                            featureGroups.push_back(std::vector<std::tuple<size_t, std::shared_ptr<FeatureContext>>>{{hash, featureContext}});
                            styleGroupNewPolygonsVector.push_back({{{}, {}}});
                            styleIndicesOffsets[styleGroupIndex] = 0;
                        }
                        styleHashToGroupMap.insert({hash, {styleGroupIndex, styleIndex}});
                    }
                }
                const auto &polygons = geometryHandler->getPolygons();

                for (int i = 0; i < polygons.size(); i++) {
                    const auto &polygon = polygons[i];

                    auto coordinates = polygon.coordinates;
                    auto indices = polygon.indices;

                    if (is3d) {
                        auto maxSegmentLength = std::min(tileAngle / std::pow(2, subdivisionFactor),
                                                         (M_PI * 2.0) / std::pow(2, subdivisionFactor));
                        PolygonHelper::subdivision(coordinates, indices, maxSegmentLength, static_cast<uint16_t>(indicesLimit));
                    }
                    if (indices.empty() || coordinates.size() >= indicesLimit) continue;

                    // Subdivision can add far more vertices than the source polygon contained.
                    // Check the final size before applying the batch offset; otherwise uint16_t
                    // indices wrap and triangles from separate rings/polygons become connected.
                    int32_t indexOffset = styleIndicesOffsets.at(styleGroupIndex);
                    const size_t finalVertexCount = coordinates.size();
                    if (indexOffset > 0 && static_cast<size_t>(indexOffset) + finalVertexCount > indicesLimit) {
                        styleGroupNewPolygonsVector[styleGroupIndex].push_back({{}, {}});
                        styleIndicesOffsets[styleGroupIndex] = 0;
                        indexOffset = 0;
                    }

                    auto &key = styleGroupNewPolygonsVector[styleGroupIndex].back().geometryKey;
                    key.kind = TileGeometryCache::Kind::Polygon;
                    key.is3d = is3d;
                    key.subdivision = is3d ? subdivisionFactor : 0;
                    key.parts.push_back({geometryHandler, static_cast<size_t>(i), styleIndex, 0, 0, 0});

                    for (auto const &index: indices) {
                        styleGroupNewPolygonsVector[styleGroupIndex].back().indices.push_back(indexOffset + index);
                    }

                    double x,y,z;
                    auto &v = styleGroupNewPolygonsVector[styleGroupIndex].back().vertices;

                    for (auto const &coordinate: coordinates) {
                        if(is3d) {
                            double sinX, cosX, sinY, cosY;
                            lut::sincos(coordinate.y, sinY, cosY);
                            lut::sincos(coordinate.x, sinX, cosX);

                            x = 1.0 * sinY * cosX - rx;
                            y = 1.0 * cosY - ry;
                            z = -1.0 * sinY * sinX - rz;
                        } else {
                            x = coordinate.x - rx;
                            y = coordinate.y - ry;
                            z = 0.0;
                        }

                        v.push_back(x);
                        v.push_back(y);
                        v.push_back(z);
                        v.push_back(styleIndex);

                    }

                    styleIndicesOffsets[styleGroupIndex] += finalVertexCount;

                    bool interactable = description->isInteractable(evalContext);
                    if (interactable) {
                        anyInteractable = true;
                        hitDetectionPolygons.emplace_back(polygon, featureContext);
                    }
                }
            }
        }

        if (anyInteractable) {
            tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsInteractable), description->identifier);
        }

        addPolygons(styleGroupNewPolygonsVector, origin);
    } else {
        auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
        tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
    }
}

void Tiled2dMapVectorPolygonTile::addPolygons(const std::vector<std::vector<ObjectDescriptions>> &styleGroupNewPolygonsVector,
                                              const Vec3D & origin) {

    if (styleGroupNewPolygonsVector.empty()) {
        auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
        tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
        return;
    }

    auto mapInterface = this->mapInterface.lock();
    auto objectFactory = mapInterface ? mapInterface->getGraphicsObjectFactory() : nullptr;
    auto converter = mapInterface ? mapInterface->getCoordinateConverterHelper() : nullptr;

    if (!mapInterface || !objectFactory || !converter || shaders.empty()) {
        return;
    }

    std::vector<std::shared_ptr<PolygonGroup2dLayerObject>> polygonGroupObjects;
    std::vector<std::shared_ptr<GraphicsObjectInterface>> newGraphicObjects;
    std::vector<std::shared_ptr<RenderObjectInterface>> newRenderObjects;

    for (int styleGroupIndex = 0; styleGroupIndex < styleGroupNewPolygonsVector.size(); styleGroupIndex++) {
        const auto &shader = shaders.at(styleGroupIndex);
        for (const auto &polygonDesc: styleGroupNewPolygonsVector[styleGroupIndex]) {
            const auto polygonObject = objectFactory->createPolygonGroup(shader->asShaderProgramInterface());
#ifdef DEBUG
            polygonObject->asGraphicsObject()->setDebugLabel(description->identifier + "_" + tileInfo.tileInfo.to_string_short());
#endif

            auto layerObject = std::make_shared<PolygonGroup2dLayerObject>(converter, polygonObject, shader);
            auto geometry = geometryCache->getOrCreate(polygonDesc.geometryKey, [&] {
                layerObject->setVertices(polygonDesc.vertices, polygonDesc.indices, origin);
                return polygonObject->getGeometry();
            });
            if (geometry) layerObject->setGeometry(geometry);

            for (const auto &config : layerObject->getRenderConfig()) {
                if (description->isRasterMask && !isStriped && geometry) {
                    newRenderObjects.push_back(std::make_shared<RasterMaskRenderObject>(
                        config->getGraphicsObject(), config->getMaskingObject(), geometry));
                } else {
                    newRenderObjects.push_back(std::make_shared<RenderObject>(config->getGraphicsObject(), config->getMaskingObject()));
                }
            }
            polygonGroupObjects.emplace_back(layerObject);
            newGraphicObjects.push_back(polygonObject->asGraphicsObject());
        }
    }

    polygons = std::move(polygonGroupObjects);
    renderObjects = std::move(newRenderObjects);
    renderMeshSegments = meshSegments;

#ifdef __APPLE__
    setupPolygons(newGraphicObjects);
#else
    auto selfActor = WeakActor(mailbox, shared_from_this()->weak_from_this());
    selfActor.message(MailboxExecutionEnvironment::graphics, MFN(&Tiled2dMapVectorPolygonTile::setupPolygons), newGraphicObjects);
#endif
}

void Tiled2dMapVectorPolygonTile::setupPolygons(const std::vector<std::shared_ptr<GraphicsObjectInterface>> &newPolygonObjects) {

    auto mapInterface = this->mapInterface.lock();
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }

    for (auto const &polygon: newPolygonObjects) {
        if (!polygon->isReady()) polygon->setup(renderingContext);
    }

    // Geometry may have been built after the last terrain notification.
    if (auto layer = vectorLayer.lock()) {
        if (auto field = layer->getTerrainHeightField()) {
            terrainDisplacement = field->terrainDisplacementFor(tileInfo.tileInfo.bounds, renderMeshSegments);
        }
    }
    applyElevation();

    auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
    tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
}

void Tiled2dMapVectorPolygonTile::updateTerrainDisplacement(std::optional<bool> draped) {
    terrainDisplacement = draped;
    applyElevation();
}

void Tiled2dMapVectorPolygonTile::applyElevation() {
    if (!terrainDisplacement) {
        return;
    }
    for (auto const &polygon : polygons) {
        polygon->setTerrainDisplacement(*terrainDisplacement, 0.0f);
    }
}

std::vector<std::shared_ptr<RenderObjectInterface>> Tiled2dMapVectorPolygonTile::generateRenderObjects() {
    return renderObjects;
}

bool Tiled2dMapVectorPolygonTile::onClickConfirmed(const Vec2F &posScreen) {
    auto mapInterface = this->mapInterface.lock();
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!camera) {
        return false;
    }
    auto point = camera->coordFromScreenPosition(posScreen);
    return performClick(point);
}

bool Tiled2dMapVectorPolygonTile::performClick(const Coord &coord) {
    auto mapInterface = this->mapInterface.lock();
    auto converter = mapInterface ? mapInterface->getCoordinateConverterHelper() : nullptr;
    auto strongSelectionDelegate = selectionDelegate.lock();
    auto strongVectorLayer = vectorLayer.lock();
    if (!strongSelectionDelegate || !converter || !strongVectorLayer) {
        return false;
    }
    const StringInterner& stringTable = strongVectorLayer->getStringInterner();

    std::vector<VectorLayerFeatureInfo> featureInfos;
    for (auto iter = hitDetectionPolygons.rbegin(); iter != hitDetectionPolygons.rend(); ++iter) {
        if (VectorTileGeometryHandler::isPointInTriangulatedPolygon(coord, std::get<0>(*iter), converter)) {
            if (multiselect) {
                featureInfos.push_back(std::get<1>(*iter)->getFeatureInfo(stringTable));
            } else if (strongSelectionDelegate->didSelectFeature(std::get<1>(*iter)->getFeatureInfo(stringTable), description->identifier,
                                                                 converter->convert(CoordinateSystemIdentifiers::EPSG4326(),coord))) {
                return true;
            }
        }
    }

    if (multiselect && !featureInfos.empty()) {
        return strongSelectionDelegate->didMultiSelectLayerFeatures(featureInfos, description->identifier, converter->convert(CoordinateSystemIdentifiers::EPSG4326(), coord));
    }

    return false;
}
