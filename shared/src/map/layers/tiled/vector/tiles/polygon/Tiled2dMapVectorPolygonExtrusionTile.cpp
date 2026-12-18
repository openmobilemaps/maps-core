/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorPolygonExtrusionTile.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "RenderObject.h"
#include "MapCameraInterface.h"
#include "earcut.hpp"
#include "Logger.h"
#include "PolygonHelper.h"
#include "PolygonExtrusionGeometry.h"
#include "CoordinateSystemIdentifiers.h"
#include "Tiled2dMapVectorStyleParser.h"
#include "TessellationSettings.h"
#include "TileSphereSubdivision.h"
#include "TextureHolderInterface.h"

#include "TrigonometryLUT.h"

Tiled2dMapVectorPolygonExtrusionTile::Tiled2dMapVectorPolygonExtrusionTile(const std::weak_ptr<MapInterface> &mapInterface,
                                                         const std::weak_ptr<Tiled2dMapVectorLayer> &vectorLayer,
                                                         const Tiled2dMapVersionedTileInfo &tileInfo,
                                                         const WeakActor<Tiled2dMapVectorLayerTileCallbackInterface> &tileCallbackInterface,
                                                         const std::shared_ptr<PolygonExtrusionVectorLayerDescription> &description,
                                                         const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                                         const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager,
                                                         const std::shared_ptr<SpriteData> &spriteData,
                                                         const std::shared_ptr<TextureHolderInterface> &spriteTexture)
        : Tiled2dMapVectorTile(mapInterface, vectorLayer, tileInfo, description, layerConfig, tileCallbackInterface, featureStateManager),
          spriteData(spriteData), spriteTexture(spriteTexture), usedKeys(std::move(description->getUsedKeys())) {
    isStyleZoomDependant = usedKeys.containsUsedKey(ValueKeys::ZOOM);
    isStyleStateDependant = usedKeys.isStateDependant();
}

void Tiled2dMapVectorPolygonExtrusionTile::updateVectorLayerDescription(const std::shared_ptr<VectorLayerDescription> &description,
                                                         const Tiled2dMapVectorTileDataVector &tileData) {
    const bool patternChanged = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(this->description)->style.hasPatternPotentially() !=
                                std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(description)->style.hasPatternPotentially();
    const auto oldRadius = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(this->description)->style.extrusionRadiusEvaluator.getValue();
    const auto newRadius = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(description)->style.extrusionRadiusEvaluator.getValue();
    const auto oldWidth = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(this->description)->style.extrusionLineWidthEvaluator.getValue();
    const auto newWidth = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(description)->style.extrusionLineWidthEvaluator.getValue();
    const bool rebuildWidth = !((!oldWidth && !newWidth) || (oldWidth && oldWidth->isEqual(newWidth)));
    const bool rebuildRounded = !((!oldRadius && !newRadius) || (oldRadius && oldRadius->isEqual(newRadius)));
    Tiled2dMapVectorTile::updateVectorLayerDescription(description, tileData);
    auto newUsedKeys = description->getUsedKeys();
    bool usedKeysContainsNewUsedKeys = usedKeys.covers(newUsedKeys);
    isStyleZoomDependant = newUsedKeys.containsUsedKey(ValueKeys::ZOOM);
    isStyleStateDependant = newUsedKeys.isStateDependant();
    usedKeys = std::move(newUsedKeys);
    lastZoom = std::nullopt;
    lastAlpha = std::nullopt;

    if (!patternChanged && !rebuildRounded && !rebuildWidth && usedKeysContainsNewUsedKeys) {
        auto selfActor = WeakActor(mailbox, shared_from_this()->weak_from_this());
        selfActor.message(MailboxExecutionEnvironment::graphics, MFN(&Tiled2dMapVectorPolygonExtrusionTile::update));

        tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this()));
    } else {
        rebuildGeometry(tileData);
    }
}

void Tiled2dMapVectorPolygonExtrusionTile::rebuildGeometry(const Tiled2dMapVectorTileDataVector &data) {
    featureGroups.clear();
    styleHashToGroupMap.clear();
    hitDetectionPolygons.clear();
    toClear.insert(toClear.end(), polygons.begin(), polygons.end());
    polygons.clear();
    patternObjects.clear();
    renderObjects.clear();
    shaders.clear();
    lineWidths.clear();
    lastZoom.reset();
    setVectorTileData(data);
}

bool Tiled2dMapVectorPolygonExtrusionTile::update() {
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

    auto polygonDescription = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(description);
    bool inZoomRange = polygonDescription->maxZoom >= zoomIdentifier && polygonDescription->minZoom <= zoomIdentifier;

    if (inZoomRange != isVisible) {
        isVisible = inZoomRange;
        for (auto const &object : renderObjects) {
            object->setHidden(!inZoomRange);
        }
    }

    if (!inZoomRange) {
        return false;
    }

    const auto state = featureStateManager ? featureStateManager->getCurrentState() : 0;
    const bool stateChanged = isStyleStateDependant && lastState != state;
    if (sourceData && (!lastZoom || stateChanged || (isStyleZoomDependant && *lastZoom != zoomIdentifier))) {
        for (const auto &[feature, width] : lineWidths) {
            if (polygonDescription->style.getExtrusionLineWidth(EvaluationContext(zoomIdentifier, dpFactor, feature, featureStateManager)) != width) {
                rebuildGeometry(sourceData);
                return true;
            }
        }
    }
    // Pattern repeat size changes only at integer zooms, even for constant sprite names.
    const bool patternZoomChanged = polygonDescription->style.extrusionPatternEvaluator.getValue() &&
        lastZoom && std::floor(*lastZoom) != std::floor(zoomIdentifier);
    if (!patternZoomChanged && lastZoom &&
        ((isStyleZoomDependant && *lastZoom == zoomIdentifier) || !isStyleZoomDependant) &&
        lastAlpha == alpha &&
        !stateChanged) {
        return false;
    }
    lastZoom = zoomIdentifier;
    lastAlpha = alpha;
    lastState = state;

    const int stylesPerFeature = 2;
    const int numAttributesPerStyle = polygonDescription->style.hasPatternPotentially() ? 20 : 12;
    size_t numStyleGroups = featureGroups.size();
    for (int styleGroupId = 0; styleGroupId < numStyleGroups; styleGroupId++) {
        std::vector<float> shaderStyles;
        shaderStyles.reserve(featureGroups.at(styleGroupId).size() * stylesPerFeature * numAttributesPerStyle);
        for (auto const &[hash, feature]: featureGroups.at(styleGroupId)) {
            const auto& ec = EvaluationContext(zoomIdentifier, dpFactor, feature, featureStateManager);
            const auto& color = polygonDescription->style.getFillColor(ec);
            const auto& opacity = polygonDescription->style.getFillOpacity(ec);
            const auto [height, base] = polygonDescription->style.getExtrusionHeights(ec);
            const bool patterned = polygonDescription->style.hasPatternPotentially();
            std::array<float, 4> atlas{0, 0, 0, 0};
            Vec2D repeat{1, 1};
            float pattern = patterned ? -1 : 0; // Missing sprites are transparent, never stale atlas data.
            if (patterned && spriteData && spriteTexture) {
                const auto name = polygonDescription->style.extrusionPatternEvaluator.getResult(
                    EvaluationContext(std::floor(zoomIdentifier), dpFactor, feature, featureStateManager), std::string()).value;
                const auto found = spriteData->sprites.find(name);
                if (found != spriteData->sprites.end()) {
                    const auto &sprite = found->second;
                    const double width = spriteTexture->getImageWidth(), height = spriteTexture->getImageHeight();
                    if (sprite.width > 0 && sprite.height > 0 && sprite.pixelRatio > 0 && width > 0 && height > 0) {
                        atlas = {float((sprite.x + 0.5) / width), float((sprite.y + 0.5) / height),
                                 float((sprite.width - 1) / width), float((sprite.height - 1) / height)};
                        const double metersPerPixel = patternMetersPerPixel / std::exp2(std::floor(zoomIdentifier));
                        repeat = Vec2D(sprite.width * metersPerPixel / sprite.pixelRatio, sprite.height * metersPerPixel / sprite.pixelRatio);
                        pattern = 1;
                    }
                }
            }
            for (int level = 0; level < stylesPerFeature; ++level) {
                shaderStyles.push_back(color.r);
                shaderStyles.push_back(color.g);
                shaderStyles.push_back(color.b);
                shaderStyles.push_back(1.0);
                shaderStyles.push_back(opacity * alpha);

                const double units = mapInterface->is3d() ? 1.0 / 6378137.0 : 1.0;
                shaderStyles.push_back((level == 0 ? height : base) * units);
                shaderStyles.push_back(polygonDescription->style.extrusionGradientEvaluator.getResult(ec, true).value ? 1.0 : 0.0);
                const auto alignment = level == 0
                    ? polygonDescription->style.extrusionHeightAlignmentEvaluator.getResult(ec, std::string("flat")).value
                    : polygonDescription->style.extrusionBaseAlignmentEvaluator.getResult(ec, std::string("terrain")).value;
                shaderStyles.push_back(alignment == "flat" ? 1.0 : 0.0);
                const double radius = polygonDescription->style.getExtrusionRadius(EvaluationContext(tileInfo.tileInfo.zoomIdentifier, dpFactor, feature, featureStateManager));
                const bool rounded = polygonDescription->style.extrusionRoundedRoofEvaluator.getResult(ec, true).value;
                shaderStyles.push_back(rounded && radius > 0 ? std::min(1.0, (height - base) / radius) : 0.0);
                shaderStyles.insert(shaderStyles.end(), {0.0f, 0.0f, 0.0f});
                if (patterned) {
                    shaderStyles.insert(shaderStyles.end(), atlas.begin(), atlas.end());
                    shaderStyles.insert(shaderStyles.end(), {float(repeat.x), float(repeat.y), pattern, 0.0f});
                }

            }
        }

        auto s = SharedBytes((int64_t)shaderStyles.data(), (int32_t)featureGroups.at(styleGroupId).size() * stylesPerFeature, numAttributesPerStyle * (int32_t)sizeof(float));
        shaders[styleGroupId]->setStyles(s);
    }

    return false;
}

void Tiled2dMapVectorPolygonExtrusionTile::clear() {
    for (auto const &polygon: polygons) {
        polygon->getPolygonObject()->clear();
    }
}

void Tiled2dMapVectorPolygonExtrusionTile::setup() {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }
    const auto &context = mapInterface->getRenderingContext();
    for (auto const &polygon: polygons) {
        if (!polygon->getPolygonObject()->isReady()) polygon->getPolygonObject()->setup(context);
    }

    applySprite();
    auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
    tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);

}

void Tiled2dMapVectorPolygonExtrusionTile::pause() {
    for (auto const &polygon: polygons) {
        if (polygon->getPolygonObject()->isReady()) polygon->getPolygonObject()->pause();
    }
}

void Tiled2dMapVectorPolygonExtrusionTile::resume() {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }
    const auto &context = mapInterface->getRenderingContext();
    for (auto const &polygon: polygons) {
        if (!polygon->getPolygonObject()->isReady()) polygon->getPolygonObject()->resume(context);
    }

    applySprite();
    auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
    tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
}

void Tiled2dMapVectorPolygonExtrusionTile::setVectorTileData(const Tiled2dMapVectorTileDataVector &tileData) {
    sourceData = tileData;
    lineWidths.clear();
    auto mapInterface = this->mapInterface.lock();
    const auto &shaderFactory = mapInterface ? mapInterface->getShaderFactory() : nullptr;
    if (!shaderFactory) {
        return;
    }

    bool is3d = mapInterface->is3d();
    const int stylesPerFeature = 2;
    auto strongVectorLayer = vectorLayer.lock();
    const bool hasElevation = is3d && strongVectorLayer && strongVectorLayer->getElevationProvider() != nullptr;

    const auto indicesLimit = std::numeric_limits<uint16_t>::max();

    if (!tileData->empty()) {

        auto convertedTileBounds = mapInterface->getCoordinateConverterHelper()->convertRectToRenderSystem(tileInfo.tileInfo.bounds);
        const RectD extrusionBounds(
            std::min(convertedTileBounds.topLeft.x, convertedTileBounds.bottomRight.x),
            std::min(convertedTileBounds.topLeft.y, convertedTileBounds.bottomRight.y),
            std::abs(convertedTileBounds.bottomRight.x - convertedTileBounds.topLeft.x),
            std::abs(convertedTileBounds.bottomRight.y - convertedTileBounds.topLeft.y));
        double cx = (convertedTileBounds.bottomRight.x + convertedTileBounds.topLeft.x) / 2.0;
        double cy = (convertedTileBounds.bottomRight.y + convertedTileBounds.topLeft.y) / 2.0;
        double rx = is3d ? 1.0 * sin(cy) * cos(cx) : cx;
        double ry = is3d ? 1.0 * cos(cy) : cy;
        double rz = is3d ? -1.0 * sin(cy) * sin(cx) : 0.0;
        auto origin = Vec3D(rx, ry, rz);
        patternMetersPerPixel = 2 * M_PI * 6378137.0 * (is3d ? std::abs(std::sin(cy)) : 1.0) / 512.0;
        auto camera = mapInterface->getCamera();
        double paintZoom = camera ? layerConfig->getZoomIdentifier(camera->getZoom()) : tileInfo.tileInfo.zoomIdentifier;

        if (!is3d) paintZoom = std::max(paintZoom, double(tileInfo.tileInfo.zoomIdentifier));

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
                    // Features whose state can diverge must not share a mutable style slot.
                    if (!usedKeys.featureStateKeys.empty()) std::hash_combine(hash, featureContext->identifier);

                    auto indexPair = styleHashToGroupMap.find(hash);
                    if (indexPair != styleHashToGroupMap.end()) {
                        styleGroupIndex = indexPair->second.first;
                        styleIndex = indexPair->second.second;
                    }

                    if (styleIndex == -1) {
                        if (!featureGroups.empty() && featureGroups.back().size() < maxStylesPerGroup / stylesPerFeature) {
                            styleGroupIndex = (int) featureGroups.size() - 1;
                            styleIndex = (int) featureGroups.back().size();
                            featureGroups[styleGroupIndex].emplace_back(hash, featureContext);
                        } else {
                            styleGroupIndex = (int) featureGroups.size();
                            styleIndex = 0;
                            auto polygonDescription = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(description);
                            auto shader = polygonDescription->style.hasPatternPotentially()
                                ? shaderFactory->createPolygonExtrusionPatternGroupShader(is3d)
                                : shaderFactory->createPolygonExtrusionGroupShader(is3d);
                            shader->asShaderProgramInterface()->setBlendMode(polygonDescription->style.getBlendMode(EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager)));
                            shaders.push_back(shader);
                            featureGroups.push_back(std::vector<std::tuple<size_t, std::shared_ptr<FeatureContext>>>{{hash, featureContext}});
                            styleGroupNewPolygonsVector.push_back({{{}, {}}});
                            styleIndicesOffsets[styleGroupIndex] = 0;
                        }
                        styleHashToGroupMap.insert({hash, {styleGroupIndex, styleIndex}});
                    }
                }
                auto &extrusionStyle = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(description)->style;
                const double lineWidth = extrusionStyle.getExtrusionLineWidth(EvaluationContext(paintZoom, dpFactor, featureContext, featureStateManager));
                lineWidths.emplace_back(featureContext, lineWidth);
                const auto &polygons = geometryHandler->getPolygons();

                for (int i = 0; i < polygons.size(); i++) {
                    const auto &polygon = polygons[i];

                    auto coordinates = polygon.coordinates;
                    auto indices = polygon.indices;

                    PolygonExtrusionGeometry extrusion;
                    auto &style = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(description)->style;
                    // Radius is a layout value, evaluated at source-tile zoom.
                    const double edgeRadius = style.getExtrusionRadius(evalContext);
                    double metricX = is3d ? 6378137.0 * std::max(1e-6, std::abs(std::sin(cy))) : 1;
                    double metricY = is3d ? 6378137.0 : 1;
                    // without terrain, extrusions only need the subdivision for the curvature of their extent;
                    // east-west edges follow a parallel, whose curvature grows with the unscaled longitude span
                    const int32_t subdivisionFactor = !is3d ? 0
                        : hasElevation ? DISPLACED_POLYGON_SUBDIVISION_FACTOR
                                       : sphereSubdivisionFactor(extrusionBounds.width, POLYGON_SUBDIVISION_FACTOR,
                                                                 tileSphereScreenPixels(mapInterface, layerConfig, tileInfo.tileInfo.zoomIdentifier));

                    std::vector<Vec2D> metric;
                    metric.reserve(coordinates.size());
                    for (auto p : coordinates) metric.emplace_back((p.x - cx) * metricX, (p.y - cy) * metricY);
                    try {
                        extrusion = PolygonExtrusionGeometry::build(metric, indices,
                            RectD((extrusionBounds.x - cx) * metricX, (extrusionBounds.y - cy) * metricY,
                                  extrusionBounds.width * metricX, extrusionBounds.height * metricY), edgeRadius,
                            is3d ? extrusionBounds.width * metricX / std::pow(2, subdivisionFactor)
                                 : std::numeric_limits<double>::infinity(), lineWidth);
                    } catch (const std::exception &error) {
                        LogError <<= std::string("Cannot extrude polygon: ") + error.what();
                        continue;
                    }
                    coordinates.clear();
                    for (const auto &vertex : extrusion.vertices)
                        coordinates.emplace_back(cx + vertex.position.x / metricX, cy + vertex.position.y / metricY);
                    indices = extrusion.indices;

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
                    key.kind = style.hasPatternPotentially() ? TileGeometryCache::Kind::PolygonExtrusionPattern : TileGeometryCache::Kind::PolygonExtrusion;
                    key.is3d = is3d;
                    key.subdivision = subdivisionFactor;
                    key.parts.push_back({geometryHandler, static_cast<size_t>(i), styleIndex, 0, 0, edgeRadius, lineWidth});

                    for (auto const &index: indices) {
                        styleGroupNewPolygonsVector[styleGroupIndex].back().indices.push_back(indexOffset + index);
                    }

                    double x,y,z;
                    auto &v = styleGroupNewPolygonsVector[styleGroupIndex].back().vertices;

                    v.reserve(v.size() + coordinates.size() * (style.hasPatternPotentially() ? 20 : 16));
                    const double ax = cx + extrusion.anchor.x / metricX, ay = cy + extrusion.anchor.y / metricY;
                    const Vec3D anchor(is3d ? std::sin(ay) * std::cos(ax) : ax, is3d ? std::cos(ay) : ay,
                                       is3d ? -std::sin(ay) * std::sin(ax) : 0);
                    const double units = is3d ? 1.0 / 6378137.0 : 1.0;
                    size_t vertexIndex = 0;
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
                        v.push_back(styleIndex * stylesPerFeature);

                        const auto &vertex = extrusion.vertices[vertexIndex];
                        const double sx = is3d ? std::sin(coordinate.x) : 0, cx = is3d ? std::cos(coordinate.x) : 0;
                        const double sy = is3d ? std::sin(coordinate.y) : 0, cy = is3d ? std::cos(coordinate.y) : 0;
                        auto tangent = [&](Vec2D value) {
                            if (!is3d) return Vec3D(value.x, value.y, 0);
                            const double sign = sy < 0 ? -1 : 1;
                            return Vec3D(-sign * sx * value.x + cy * cx * value.y,
                                         -sy * value.y, -sign * cx * value.x - cy * sx * value.y);
                        };
                        auto normal = tangent(vertex.normal);
                        auto inset = tangent(vertex.inset);
                        v.insert(v.end(), {float(normal.x), float(normal.y), float(normal.z), float(vertex.level),
                            float(inset.x * units), float(inset.y * units), float(inset.z * units), float(vertex.drop * units),
                            float(anchor.x), float(anchor.y), float(anchor.z), float(vertex.normalUp)});
                        if (style.hasPatternPotentially()) {
                            v.insert(v.end(), {float(vertex.patternPosition.x), float(vertex.patternPosition.y), float(vertex.wall), 0.0f});
                        }

                        ++vertexIndex;
                    }

                    styleIndicesOffsets[styleGroupIndex] += finalVertexCount;

                    bool interactable = description->isInteractable(evalContext);
                    if (interactable) {
                        anyInteractable = true;
                        if (lineWidth > 0) {
                            hitDetectionPolygons.emplace_back(VectorTileGeometryHandler::TriangulatedPolygon(
                                std::move(coordinates), std::move(indices)), featureContext);
                        } else {
                            hitDetectionPolygons.emplace_back(polygon, featureContext);
                        }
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

void Tiled2dMapVectorPolygonExtrusionTile::addPolygons(const std::vector<std::vector<ObjectDescriptions>> &styleGroupNewPolygonsVector,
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

    for (int styleGroupIndex = 0; styleGroupIndex < styleGroupNewPolygonsVector.size(); styleGroupIndex++) {
        const auto &shader = shaders.at(styleGroupIndex);
        for (const auto &polygonDesc: styleGroupNewPolygonsVector[styleGroupIndex]) {
            std::shared_ptr<PolygonGroup2dInterface> polygonObject;
            if (std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(description)->style.hasPatternPotentially()) {
                auto pattern = objectFactory->createPolygonExtrusionPatternGroup(shader->asShaderProgramInterface());
                polygonObject = pattern->asPolygonGroup2dInterface();
                patternObjects.push_back(std::move(pattern));
            } else {
                polygonObject = objectFactory->createPolygonGroup(shader->asShaderProgramInterface());
            }
#ifdef DEBUG
            polygonObject->asGraphicsObject()->setDebugLabel(description->identifier + "_" + tileInfo.tileInfo.to_string_short());
#endif

            auto layerObject = std::make_shared<PolygonGroup2dLayerObject>(converter, polygonObject, shader);
            auto geometry = geometryCache->getOrCreate(polygonDesc.geometryKey, [&] {
                layerObject->setVertices(polygonDesc.vertices, polygonDesc.indices, origin);
                return polygonObject->getGeometry();
            });
            if (geometry) layerObject->setGeometry(geometry);

            polygonGroupObjects.emplace_back(layerObject);
            newGraphicObjects.push_back(polygonObject->asGraphicsObject());
        }
    }

    polygons = polygonGroupObjects;

    std::vector<std::shared_ptr<RenderObjectInterface>> newRenderObjects;
    for (auto const &object : polygons) {
        for (const auto &config : object->getRenderConfig()) {
            newRenderObjects.push_back(std::make_shared<RenderObject>(config->getGraphicsObject(), config->getMaskingObject()));
        }
    }
    renderObjects = newRenderObjects;

#ifdef __APPLE__
    setupPolygons(newGraphicObjects);
#else
    auto selfActor = WeakActor(mailbox, shared_from_this()->weak_from_this());
    selfActor.message(MailboxExecutionEnvironment::graphics, MFN(&Tiled2dMapVectorPolygonExtrusionTile::setupPolygons), newGraphicObjects);
#endif
}

void Tiled2dMapVectorPolygonExtrusionTile::setupPolygons(const std::vector<std::shared_ptr<GraphicsObjectInterface>> &newPolygonObjects) {

    auto mapInterface = this->mapInterface.lock();
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }

    for (auto const &polygon: newPolygonObjects) {
        if (!polygon->isReady()) polygon->setup(renderingContext);
    }

    applyElevation();

    applySprite();
    auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
    tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
}

void Tiled2dMapVectorPolygonExtrusionTile::setSpriteData(const std::string &spriteId,
    const std::shared_ptr<SpriteData> &data, const std::shared_ptr<TextureHolderInterface> &texture) {
    if (spriteId != "default") return;
    spriteData = data;
    spriteTexture = texture;
    lastZoom.reset();
    applySprite();
}

void Tiled2dMapVectorPolygonExtrusionTile::applySprite() {
    auto map = mapInterface.lock();
    if (!map) return;
    for (const auto &object : patternObjects) {
        if (spriteTexture) object->loadTexture(map->getRenderingContext(), spriteTexture);
        else object->removeTexture();
    }
}

void Tiled2dMapVectorPolygonExtrusionTile::updateTerrainDisplacement(std::optional<bool> draped) {
    terrainDisplacement = draped;
    applyElevation();
}

void Tiled2dMapVectorPolygonExtrusionTile::applyElevation() {
    if (!terrainDisplacement) {
        return;
    }

    for (auto const &polygon : polygons) {
        polygon->setTerrainDisplacement(*terrainDisplacement, 0.0f);
    }
    for (auto const &pattern : patternObjects) {
        pattern->asPolygonGroup2dInterface()->setTerrainDisplacement(*terrainDisplacement, 0.0f);
    }
}

std::vector<std::shared_ptr<RenderObjectInterface>> Tiled2dMapVectorPolygonExtrusionTile::generateRenderObjects() {
    return renderObjects;
}

bool Tiled2dMapVectorPolygonExtrusionTile::onClickConfirmed(const Vec2F &posScreen) {
    auto mapInterface = this->mapInterface.lock();
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!camera) {
        return false;
    }
    auto point = camera->coordFromScreenPosition(posScreen);
    return performClick(point);
}

bool Tiled2dMapVectorPolygonExtrusionTile::performClick(const Coord &coord) {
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
