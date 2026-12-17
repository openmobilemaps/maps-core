/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorLineTile.h"
#include "VerticalLineTileMask.h"
#include "MapCameraInterface.h"
#include "RenderObject.h"
#include "LineGeometryBuilder.h"
#include "LineHelper.h"
#include "TessellationSettings.h"
#include "TileSphereSubdivision.h"
#include <array>
#include "Tiled2dMapVectorLayerConfig.h"
#include "Tiled2dMapVectorStyleParser.h"

Tiled2dMapVectorLineTile::Tiled2dMapVectorLineTile(const std::weak_ptr<MapInterface> &mapInterface,
                                                   const std::weak_ptr<Tiled2dMapVectorLayer> &vectorLayer,
                                                   const Tiled2dMapVersionedTileInfo &tileInfo,
                                                   const WeakActor<Tiled2dMapVectorLayerTileCallbackInterface> &tileCallbackInterface,
                                                   const std::shared_ptr<LineVectorLayerDescription> &description,
                                                   const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                                   const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager)
        : Tiled2dMapVectorTile(mapInterface, vectorLayer, tileInfo, description, layerConfig, tileCallbackInterface, featureStateManager),
          usedKeys(description->getUsedKeys()), selectionSizeFactor(description->selectionSizeFactor) {
    isStyleZoomDependant = usedKeys.usedKeys.contains(ValueKeys::ZOOM);
    isStyleStateDependant = usedKeys.isStateDependant();

    isSimpleLine = description->style.isSimpleLine();
}

void Tiled2dMapVectorLineTile::updateVectorLayerDescription(const std::shared_ptr<VectorLayerDescription> &description,
                                                      const Tiled2dMapVectorTileDataVector &tileData) {
    const bool wasVertical = std::static_pointer_cast<LineVectorLayerDescription>(this->description)->style.lineVertical;
    const bool hadMetrics = std::static_pointer_cast<LineVectorLayerDescription>(this->description)->style.requiresLineMetrics();
    const bool wasSimple = isSimpleLine;
    Tiled2dMapVectorTile::updateVectorLayerDescription(description, tileData);
    const auto lineDescription = std::static_pointer_cast<LineVectorLayerDescription>(description);
    isSimpleLine = lineDescription->style.isSimpleLine();
    auto newUsedKeys = description->getUsedKeys();
    bool usedKeysContainsNewUsedKeys = usedKeys.covers(newUsedKeys);
    isStyleZoomDependant = newUsedKeys.containsUsedKey(ValueKeys::ZOOM);
    isStyleStateDependant = newUsedKeys.isStateDependant();
    usedKeys = std::move(newUsedKeys);
    lastZoom = std::nullopt;
    lastAlpha = std::nullopt;

    if (wasVertical == lineDescription->style.lineVertical && usedKeysContainsNewUsedKeys && wasSimple == isSimpleLine && hadMetrics == lineDescription->style.requiresLineMetrics()) {
        auto selfActor = WeakActor(mailbox, shared_from_this()->weak_from_this());
        selfActor.message(MailboxExecutionEnvironment::graphics, MFN(&Tiled2dMapVectorLineTile::update));
        
        tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this()));
    } else {
        rebuildGeometry(tileData);
    }
}

void Tiled2dMapVectorLineTile::rebuildGeometry(const Tiled2dMapVectorTileDataVector &tileData) {
    reusableLineStyles.clear();
    reusableSimpleLineStyles.clear();
    capTypes.clear();
    joinTypes.clear();
    dotted.clear();
    featureGroups.clear();
    styleHashToGroupMap.clear();
    hitDetection.clear();
    toClear.insert(toClear.begin(), lines.begin(), lines.end());
    lines.clear();
    renderObjects.clear();
    shaders.clear();
    gradientInitialized = false;
    // the replacement shaders need their style buffers on the next update
    lastZoom = std::nullopt;
    lastAlpha = std::nullopt;
    setVectorTileData(tileData);
}

bool Tiled2dMapVectorLineTile::update() {
    if (!toClear.empty()) {
        for (auto const &line: toClear) {
            line->getLineObject()->clear();
        }
        toClear.clear();
    }

    if (shaders.empty()) {
        hasAnimatedLineStyles = false;
        return false;
    }
    
    auto mapInterface = this->mapInterface.lock();
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!mapInterface || !camera) {
        hasAnimatedLineStyles = false;
        return false;
    }

    const double cameraZoom = camera->getZoom();
    double zoomIdentifier = layerConfig->getZoomIdentifier(cameraZoom);

    if (!mapInterface->is3d()) {
        zoomIdentifier = std::max(zoomIdentifier, (double) tileInfo.tileInfo.zoomIdentifier);
    }


    auto zoom = layerConfig->getZoomFactorAtIdentifier(floor(zoomIdentifier));
    auto scalingFactor = (camera->asCameraInterface()->getScalingFactor() / cameraZoom) * zoom;
    
    auto lineDescription = std::static_pointer_cast<LineVectorLayerDescription>(description);
    bool inZoomRange = lineDescription->maxZoom >= zoomIdentifier && lineDescription->minZoom <= zoomIdentifier;

    if (inZoomRange != isVisible) {
        isVisible = inZoomRange;
        for (auto const &object : renderObjects) {
            object->setHidden(!inZoomRange);
        }
    }

    if (!inZoomRange) {
        hasAnimatedLineStyles = false;
        return false;
    }

    for (auto const &line: lines) {
        line->setScalingFactor(scalingFactor);
    }

    if (lastAlpha == alpha &&
        lastZoom &&
        ((isStyleZoomDependant && *lastZoom == zoomIdentifier) || !isStyleZoomDependant) && !isStyleStateDependant) {
        return hasAnimatedLineStyles;
    }

    lastZoom = zoomIdentifier;
    lastAlpha = alpha;
    hasAnimatedLineStyles = false;

    const auto expression = lineDescription->style.lineGradient;
    const auto gradientKeys = expression ? expression->getUsedKeys() : UsedKeysCollection{};
    const auto state = featureStateManager ? featureStateManager->getCurrentState() : 0;
    if ((expression || cachedGradientExpression) && (!gradientInitialized || expression != cachedGradientExpression ||
        (gradientKeys.containsUsedKey(ValueKeys::ZOOM) && gradientZoom != zoomIdentifier) ||
        (gradientKeys.isStateDependant() && gradientState != state))) {
        std::array<float, 256 * 4> gradient{};
        if (expression) {
            auto feature = std::make_shared<FeatureContext>();
            auto context = EvaluationContext(zoomIdentifier, dpFactor, feature, featureStateManager);
            for (size_t i = 0; i < 256; ++i) {
                context.lineProgress = double(i) / 255.0;
                const auto color = expression->evaluateOr(context, Color(0, 0, 0, 0));
                gradient[i * 4] = color.r * color.a;
                gradient[i * 4 + 1] = color.g * color.a;
                gradient[i * 4 + 2] = color.b * color.a;
                gradient[i * 4 + 3] = color.a;
            }
        }
        if (!gradientInitialized || (!cachedGradient || gradient != *cachedGradient) || bool(expression) != bool(cachedGradientExpression)) {
            const auto bytes = SharedBytes(reinterpret_cast<int64_t>(gradient.data()), expression ? 256 : 0, 4 * sizeof(float));
            for (const auto &shader : shaders) shader->setGradient(bytes);
        }
        if (expression) {
            if (!cachedGradient) cachedGradient = std::make_unique<std::array<float, 256 * 4>>();
            *cachedGradient = gradient;
        } else cachedGradient.reset();
        cachedGradientExpression = expression;
        gradientInitialized = true;
        gradientZoom = zoomIdentifier;
        gradientState = state;
    }

    if (lineDescription->style.requiresLineMetrics()) {
        auto feature = std::make_shared<FeatureContext>();
        const auto trim = lineDescription->style.getLineTrim(EvaluationContext(zoomIdentifier, dpFactor, feature, featureStateManager));
        for (const auto &shader : shaders) shader->setLineTrim(SharedBytes(reinterpret_cast<int64_t>(trim.data()), 8, sizeof(float)));
    }

    size_t numStyleGroups = featureGroups.size();
    for (int styleGroupId = 0; styleGroupId < numStyleGroups; styleGroupId++) {
        int i = 0;
        bool needsUpdate = false;
        for (auto const &[key, feature]: featureGroups[styleGroupId]) {
            auto const &context = EvaluationContext(zoomIdentifier, dpFactor, feature, featureStateManager);
            if (isSimpleLine) {
                auto &style = reusableSimpleLineStyles[styleGroupId][i];

                // color
                auto color = inZoomRange ? lineDescription->style.getLineColor(context) : Color(0.0, 0.0, 0.0, 0.0);
                if (toHalfFloat(color.r) != style.colorR ||
                    toHalfFloat(color.g) != style.colorG ||
                    toHalfFloat(color.b) != style.colorB ||
                    toHalfFloat(color.a) != style.colorA) {
                    style.colorR = toHalfFloat(color.r);
                    style.colorG = toHalfFloat(color.g);
                    style.colorB = toHalfFloat(color.b);
                    style.colorA = toHalfFloat(color.a);
                    needsUpdate = true;
                }

                // opacity
                float opacity = inZoomRange ? lineDescription->style.getLineOpacity(context) * alpha : 0.0;
                if (toHalfFloat(opacity) != style.opacity) {
                    style.opacity = toHalfFloat(opacity);
                    needsUpdate = true;
                }

                // width
                float width = inZoomRange ? lineDescription->style.getLineWidth(context) : 0.0;
                if (toHalfFloat(width) != style.width) {
                    style.width = toHalfFloat(width);
                    needsUpdate = true;
                }

                // line caps
                auto lineCap = lineDescription->style.getLineCap(context);

                auto cap = 1;
                switch(lineCap){
                    case LineCapType::BUTT: { cap = 0; break; }
                    case LineCapType::ROUND: { cap = 1; break; }
                    case LineCapType::SQUARE: { cap = 2; break; }
                    default: { cap = 1; }
                }

                if (toHalfFloat(cap) != style.lineCap) {
                    style.lineCap = toHalfFloat(cap);
                    needsUpdate = true;
                }
            } else {
                auto &style = reusableLineStyles[styleGroupId][i];
                // color
                auto color = inZoomRange ? lineDescription->style.getLineColor(context) : Color(0.0, 0.0, 0.0, 0.0);
                if (toHalfFloat(color.r) != style.colorR ||
                    toHalfFloat(color.g) != style.colorG ||
                    toHalfFloat(color.b) != style.colorB ||
                    toHalfFloat(color.a) != style.colorA) {
                    style.colorR = toHalfFloat(color.r);
                    style.colorG = toHalfFloat(color.g);
                    style.colorB = toHalfFloat(color.b);
                    style.colorA = toHalfFloat(color.a);
                    needsUpdate = true;
                }

                // opacity
                float opacity = inZoomRange ? lineDescription->style.getLineOpacity(context) * alpha : 0.0;
                if (toHalfFloat(opacity) != style.opacity) {
                    style.opacity = toHalfFloat(opacity);
                    needsUpdate = true;
                }

                // blue
                float blur = inZoomRange ? lineDescription->style.getLineBlur(context) : 0.0;
                if (toHalfFloat(blur) != style.blur) {
                    style.blur = toHalfFloat(blur);
                    needsUpdate = true;
                }

                // width
                float width = inZoomRange ? lineDescription->style.getLineWidth(context) : 0.0;
                if (toHalfFloat(width) != style.width) {
                    style.width = toHalfFloat(width);
                    needsUpdate = true;
                }

                auto gapWidth = inZoomRange ? lineDescription->style.getLineGapWidth(context) : 0.0;
                auto renderedWidth = gapWidth > 0.0 ? gapWidth + 2.0 * width : width;
                if (toHalfFloat(renderedWidth) != style.renderedWidth) {
                    style.renderedWidth = toHalfFloat(renderedWidth);
                    needsUpdate = true;
                }

                // Anchor dash spacing within each zoom level while the stroke width interpolates.
                const EvaluationContext dashContext(std::floor(zoomIdentifier), dpFactor, feature, featureStateManager);
                const auto dashWidth = toHalfFloat(lineDescription->style.getLineWidth(dashContext));
                if (dashWidth != style.dashWidth) {
                    style.dashWidth = dashWidth;
                    needsUpdate = true;
                }

                // dashes
                auto dashArray = inZoomRange ? lineDescription->style.getLineDashArray(context) : std::vector<float>{};
                auto dn = dashArray.size();
                auto dValue0 = dn > 0 ? dashArray[0] : 0.0;
                auto dValue1 = (dn > 1 ? dashArray[1] : 0.0) + dValue0;
                auto dValue2 = (dn > 2 ? dashArray[2] : 0.0) + dValue1;
                auto dValue3 = (dn > 3 ? dashArray[3] : 0.0) + dValue2;

                if (style.numDashValue != toHalfFloat(static_cast<float>(dn)) ||
                    toHalfFloat(dValue0) != style.dashValue0 ||
                    toHalfFloat(dValue1) != style.dashValue1 ||
                    toHalfFloat(dValue2) != style.dashValue2 ||
                    toHalfFloat(dValue3) != style.dashValue3) {
                    style.numDashValue = toHalfFloat(static_cast<float>(dn));
                    style.dashValue0 = toHalfFloat(dValue0);
                    style.dashValue1 = toHalfFloat(dValue1);
                    style.dashValue2 = toHalfFloat(dValue2);
                    style.dashValue3 = toHalfFloat(dValue3);

                    needsUpdate = true;
                }

                auto dashFade = toHalfFloat(inZoomRange ? lineDescription->style.getLineDashFade(context) : 0.0);
                if (dashFade != style.dashFade) {
                    style.dashFade = dashFade;
                    needsUpdate = true;
                }

                auto dashAnimationSpeed = inZoomRange ? lineDescription->style.getLineDashAnimationSpeed(context) : 0.0;
                if (std::abs(dashAnimationSpeed) > std::numeric_limits<float>().epsilon()) {
                    hasAnimatedLineStyles = true;
                }
                if (toHalfFloat(dashAnimationSpeed) != style.dashAnimationSpeed) {
                    style.dashAnimationSpeed = toHalfFloat(dashAnimationSpeed);
                    needsUpdate = true;
                }

                const auto vertical = toHalfFloat(mapInterface->is3d() && lineDescription->style.lineVertical ? 1.0f : 0.0f);
                const auto anchor = toHalfFloat(lineDescription->style.getLineAnchor(context));
                const auto verticalFade = toHalfFloat(lineDescription->style.getLineVerticalFade(context));
                if (style.vertical != vertical || style.anchor != anchor || style.verticalFade != verticalFade) {
                    style.vertical = vertical;
                    style.anchor = anchor;
                    style.verticalFade = verticalFade;
                    needsUpdate = true;
                }

                // offset
                auto offset = inZoomRange ? lineDescription->style.getLineOffset(context) : 0.0;
                if(toHalfFloat(offset) != style.offset) {
                    style.offset = toHalfFloat(offset);
                    needsUpdate = true;
                }

                // dotted
                bool lineDotted = lineDescription->style.getLineDotted(context);

                auto dotted = lineDotted ? 1 : 0;
                if(toHalfFloat(dotted) != style.dotted) {
                    style.dotted = toHalfFloat(dotted);
                    needsUpdate = true;
                }

                // dotted skew
                auto dottedSkew = lineDescription->style.getLineDottedSkew(context);
                if(toHalfFloat(dottedSkew) != style.dottedSkew) {
                    style.dottedSkew = toHalfFloat(dottedSkew);
                    needsUpdate = true;
                }
            }
            
            i++;
        }

        if (needsUpdate) {
            if (isSimpleLine) {
                auto &styles = reusableSimpleLineStyles[styleGroupId];
                auto buffer = SharedBytes((int64_t)styles.data(), (int)styles.size(), sizeof(ShaderSimpleLineStyle));
                shaders[styleGroupId]->setStyles(buffer);
            } else {
                auto &styles = reusableLineStyles[styleGroupId];
                auto buffer = SharedBytes((int64_t)styles.data(), (int)styles.size(), sizeof(ShaderLineStyle));
                shaders[styleGroupId]->setStyles(buffer);
            }
        }
    }

    return hasAnimatedLineStyles;
}

void Tiled2dMapVectorLineTile::clear() {
    for (auto const &line: toClear) {
        line->getLineObject()->clear();
    }
    toClear.clear();
    for (auto const &line: lines) {
        line->getLineObject()->clear();
    }
}

void Tiled2dMapVectorLineTile::setup() {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }
    const auto &context = mapInterface->getRenderingContext();
    for (auto const &line: lines) {
        auto const &lineObject = line->getLineObject();
        if (!lineObject->isReady()) lineObject->setup(context);
    }
    auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
    tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
}

void Tiled2dMapVectorLineTile::pause() {
    for (auto const &line: lines) {
        if (line->getLineObject()->isReady()) line->getLineObject()->pause();
    }
}

void Tiled2dMapVectorLineTile::resume() {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }
    const auto &context = mapInterface->getRenderingContext();
    for (auto const &line: lines) {
        auto const &lineObject = line->getLineObject();
        if (!lineObject->isReady()) lineObject->resume(context);
    }
    auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
    tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
}

void Tiled2dMapVectorLineTile::setVectorTileData(const Tiled2dMapVectorTileDataVector &tileData) {

    auto mapInterface = this->mapInterface.lock();
    const auto &shaderFactory = mapInterface ? mapInterface->getShaderFactory() : nullptr;
    if (!shaderFactory) {
        return;
    }

    bool is3d = mapInterface->is3d();

    // lines draped onto the terrain need a finer subdivision to follow it between vertices
    auto strongVectorLayer = vectorLayer.lock();
    const bool hasElevation = is3d && strongVectorLayer && strongVectorLayer->getElevationProvider() != nullptr;
    builtWithElevation = hasElevation;
    lastTileData = tileData;
    // Without terrain, 3D lines keep at most 2 segments per tile width: their vertices are dense
    // anyway, and splitting long segments further costs GPU time on country and globe views without a
    // visible effect. Detailed tiles that are practically flat need no split at all.
    if (hasElevation) {
        meshSegments = 1 << DISPLACED_LINE_MESH_SUBDIVISION_FACTOR;
    } else if (is3d) {
        meshSegments = 1 << tileSphereSubdivisionFactor(mapInterface, layerConfig, tileInfo.tileInfo, 1);
    } else {
        meshSegments = 2;
    }
    const double subdivisionDenominator = meshSegments;

    if (!tileData->empty()) {
        // Track how many coordinates are in each style group's current subgroup
        std::unordered_map<int, uint32_t> subGroupVertexCount;
        // Get a (conservative) estimate of the maximum number of line coordinates allowed per object
        const size_t maxNumLineCoords = LineGeometryBuilder::getMaxNumLineCoordsForVertexLimit(maxNumLineVertices);

        // Main container: [styleGroup][subGroup][line] = (coordinates, styleIndex)
        // This allows splitting large groups into multiple graphics objects
        std::vector<std::vector<std::vector<std::tuple<std::vector<Vec2D>, int>>>> styleGroupNewLinesVector;

        // Working container for current subgroup being built for each style group
        std::vector<std::vector<std::tuple<std::vector<Vec2D>, int>>> styleGroupLineSubGroupVector;

        std::vector<std::vector<std::vector<TileGeometryCache::Part>>> geometryParts;

        bool anyInteractable = false;

        auto lineDescription = std::dynamic_pointer_cast<LineVectorLayerDescription>(description);

        std::unordered_map<size_t, bool> filterCache;

        for (auto featureIt = tileData->rbegin(); featureIt != tileData->rend(); ++featureIt) {
            std::shared_ptr<FeatureContext> featureContext = std::get<0>(*featureIt);
            
            if (featureContext->geomType != vtzero::GeomType::POLYGON && featureContext->geomType != vtzero::GeomType::LINESTRING) { continue; }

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
                int styleGroupIndex = -1;
                int styleIndex = -1;
                const bool hasMetrics = lineDescription->style.requiresLineMetrics();
                auto selectStyle = [&] {
                    styleGroupIndex = -1;
                    styleIndex = -1;
                    auto const hash = usedKeys.getHash(evalContext);

                    auto indexPair = styleHashToGroupMap.find(hash);
                    if (!hasMetrics && indexPair != styleHashToGroupMap.end()) {
                        styleGroupIndex = indexPair->second.first;
                        styleIndex = indexPair->second.second;
                    }

                    if (styleIndex == -1) {

                        auto lineCapValue = lineDescription->style.lineCapEvaluator.getValue();
                        LineCapType capType = LineCapType::BUTT;
                        if (lineCapValue) {
                            capType = lineCapValue->evaluateOr(evalContext, capType);
                        }

                        auto lineJoinValue = lineDescription->style.lineJoinEvaluator.getValue();
                        LineJoinType joinType = LineJoinType::MITER;
                        if (lineJoinValue) {
                            joinType = lineJoinValue->evaluateOr(evalContext, joinType);
                        }

                        auto dottedValue = lineDescription->style.lineDottedEvaluator.getValue();
                        bool isDotted = false;
                        if (dottedValue) {
                            isDotted = dottedValue->evaluateOr(evalContext, isDotted);
                        }

                        if (!featureGroups.empty() && featureGroups.back().size() < maxStylesPerGroup) {
                            styleGroupIndex = (int) featureGroups.size() - 1;
                            styleIndex = (int) featureGroups.back().size();
                            featureGroups.at(styleGroupIndex).push_back({ hash, featureContext });
                            if (isSimpleLine) {
                                reusableSimpleLineStyles.at(styleGroupIndex).push_back( ShaderSimpleLineStyle {0});
                            } else {
                                reusableLineStyles.at(styleGroupIndex).push_back(ShaderLineStyle {0});
                            }
                        } else {
                            styleGroupIndex = (int) featureGroups.size();
                            styleIndex = 0;
                            auto shader = isSimpleLine ? (is3d ? shaderFactory->createUnitSphereSimpleLineGroupShader() : shaderFactory->createSimpleLineGroupShader()) : (is3d ? shaderFactory->createUnitSphereLineGroupShader() : shaderFactory->createLineGroupShader());
                            auto lineDescription = std::static_pointer_cast<LineVectorLayerDescription>(description);
                            shader->asShaderProgramInterface()->setBlendMode(lineDescription->style.getBlendMode(EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager)));
                            if (lineDescription->style.requiresLineMetrics()) {
                                const auto trim = lineDescription->style.getLineTrim(EvaluationContext(0.0, dpFactor, featureContext, featureStateManager));
                                shader->setLineTrim(SharedBytes(reinterpret_cast<int64_t>(trim.data()), 8, sizeof(float)));
                            }
                            shaders.push_back(shader);
                            capTypes.push_back(capType);
                            joinTypes.push_back(joinType);
                            dotted.push_back(isDotted);
                            if (isSimpleLine) {
                                reusableSimpleLineStyles.push_back({  ShaderSimpleLineStyle {0} });
                            } else {
                                reusableLineStyles.push_back({ ShaderLineStyle {0} });
                            }
                            styleGroupLineSubGroupVector.push_back(std::vector<std::tuple<std::vector<Vec2D>, int>>());
                            styleGroupNewLinesVector.push_back({});
                            geometryParts.push_back({{}});
                            featureGroups.push_back(std::vector<std::tuple<size_t, std::shared_ptr<FeatureContext>>>{{hash, featureContext}});
                        }
                        if (!hasMetrics) styleHashToGroupMap.insert({hash, {styleGroupIndex, styleIndex}});
                    }
                    subGroupVertexCount.try_emplace(styleGroupIndex, 0);
                };

                const std::shared_ptr<VectorTileGeometryHandler> geometryHandler = std::get<1>(*featureIt);
                if (lineDescription->style.requiresLineMetrics() && geometryHandler->lineProgress.empty()) continue;
                bool isInteractable = description->isInteractable(evalContext);
                std::vector<std::vector<::Vec2D>> lineCoordinatesVector;

                const auto &sourceLines = geometryHandler->getLineCoordinates();
                for (size_t lineIndex = 0; lineIndex < sourceLines.size(); ++lineIndex) {
                    const auto &lineCoordinates = sourceLines[lineIndex];
                    if (lineCoordinates.empty()) { continue; }

                    auto maxSegmentLength = std::abs(tileInfo.tileInfo.bounds.bottomRight.x - tileInfo.tileInfo.bounds.topLeft.x) / subdivisionDenominator;

                    const auto &coordinates = is3d ? LineHelper::subdividePolyline(lineCoordinates, maxSegmentLength) : lineCoordinates;

                    for (size_t coordinateOffset = 0; coordinateOffset < coordinates.size(); coordinateOffset += (maxNumLineCoords - 1)) {
                        // Split line, if it is too long for the given limits
                        size_t excludingEndOffset = std::min(coordinateOffset + maxNumLineCoords, coordinates.size());
                        size_t startOffset = coordinateOffset > 0 ? coordinateOffset - 1 : 0; // always include first coordinate of last split (if any)

                        selectStyle();
                        uint64_t newLineVertexCount = LineGeometryBuilder::estimateVertexCount(excludingEndOffset - startOffset);
                        uint64_t vertexCount = subGroupVertexCount[styleGroupIndex];

                        // Check if adding this line would exceed vertex limit for current subgroup
                        // Split into new subgroup if we exceed the limit
                        if (newLineVertexCount + vertexCount > maxNumLineVertices
                            && !styleGroupLineSubGroupVector[styleGroupIndex].empty()) {
                            // Move current subgroup to final container
                            styleGroupNewLinesVector[styleGroupIndex].push_back(styleGroupLineSubGroupVector[styleGroupIndex]);
                            // Clear current subgroup
                            styleGroupLineSubGroupVector[styleGroupIndex].clear();
                            geometryParts[styleGroupIndex].push_back({});
                            subGroupVertexCount[styleGroupIndex] = 0;
                        }

                        styleGroupLineSubGroupVector[styleGroupIndex].push_back({std::vector<::Vec2D>(coordinates.begin() + startOffset, coordinates.begin() + excludingEndOffset), std::min(maxStylesPerGroup - 1, styleIndex)});
                        geometryParts[styleGroupIndex].back().push_back({geometryHandler, lineIndex,
                            std::min(maxStylesPerGroup - 1, styleIndex), startOffset, excludingEndOffset});
                        subGroupVertexCount[styleGroupIndex] += newLineVertexCount;
                    }

                    if (isInteractable) {
                        lineCoordinatesVector.push_back(coordinates);
                    }
                }

                if (isInteractable) {
                    anyInteractable = true;
                    hitDetection.push_back({lineCoordinatesVector, featureContext});
                }
            }
        }

        // Finalize all subgroups - move any remaining lines to final container
        for (int styleGroupIndex = 0; styleGroupIndex < styleGroupLineSubGroupVector.size(); styleGroupIndex++) {
            const auto &lineSubGroup = styleGroupLineSubGroupVector[styleGroupIndex];
            if (!lineSubGroup.empty() && subGroupVertexCount[styleGroupIndex] > 0) {
                styleGroupNewLinesVector[styleGroupIndex].push_back(lineSubGroup);
            }
        }

        if (anyInteractable) {
            tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsInteractable), description->identifier);
        }

        addLines(styleGroupNewLinesVector, geometryParts, is3d ? subdivisionDenominator : 0.0);
    } else {
        auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
        tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
    }
}


void Tiled2dMapVectorLineTile::addLines(const std::vector<std::vector<std::vector<std::tuple<std::vector<Vec2D>, int>>>> &styleIdLinesVector,
                                      const std::vector<std::vector<std::vector<TileGeometryCache::Part>>> &geometryParts,
                                      double subdivision) {
    if (styleIdLinesVector.empty()) {
        auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
        tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
        return;
    }

    auto mapInterface = this->mapInterface.lock();
    const auto &objectFactory = mapInterface ? mapInterface->getGraphicsObjectFactory() : nullptr;
    const auto &coordinateConverterHelper = mapInterface ? mapInterface->getCoordinateConverterHelper() : nullptr;
    if (!objectFactory || !coordinateConverterHelper) {
        return;
    }

    std::vector<std::shared_ptr<LineGroup2dLayerObject>> lineGroupObjects;
    std::vector<std::shared_ptr<GraphicsObjectInterface>> newGraphicObjects;

    bool is3d = mapInterface->is3d();
    const bool vertical = is3d && std::static_pointer_cast<LineVectorLayerDescription>(description)->style.lineVertical;
    const bool maskVertical = vertical && layerConfig->getZoomInfo().maskTile;
    // The displaced mesh is only needed with a terrain source; tiles loaded before it are rebuilt in
    // updateTerrainDisplacement.
    const bool prepareDisplacedGeometry = builtWithElevation && !vertical && DISPLACED_LINE_SUBDIVISION_FACTOR > 0;
    const bool compactVertices = geometryCache->compactLineVertices(description->sourceLayer) &&
        !std::static_pointer_cast<LineVectorLayerDescription>(description)->style.usesLineDistance();
    auto convertedTileBounds = mapInterface->getCoordinateConverterHelper()->convertRectToRenderSystem(tileInfo.tileInfo.bounds);
    double cx = (convertedTileBounds.bottomRight.x + convertedTileBounds.topLeft.x) / 2.0;
    double cy = (convertedTileBounds.bottomRight.y + convertedTileBounds.topLeft.y) / 2.0;
    double rx = is3d ? 1.0 * sin(cy) * cos(cx) : cx;
    double ry = is3d ? 1.0 * cos(cy) : cy;
    double rz = is3d ? -1.0 * sin(cy) * sin(cx) : 0.0;
    auto origin = Vec3D(rx, ry, rz);


    for (int styleGroupIndex = 0; styleGroupIndex < styleIdLinesVector.size(); styleGroupIndex++) {
        for (size_t subgroup = 0; subgroup < styleIdLinesVector[styleGroupIndex].size(); ++subgroup) {
            const auto &lineSubGroup = styleIdLinesVector[styleGroupIndex][subgroup];
            const auto &shader = shaders.at(styleGroupIndex);
            const auto capType = capTypes.at(styleGroupIndex);
            const auto joinType = joinTypes.at(styleGroupIndex);
            const auto optimizeForDots = dotted.at(styleGroupIndex);
            auto lineGroupGraphicsObject = objectFactory->createLineGroup(shader->asShaderProgramInterface());

#ifdef DEBUG
            lineGroupGraphicsObject->asGraphicsObject()->setDebugLabel(description->identifier + "_" + tileInfo.tileInfo.to_string_short());
#endif
            auto lineGroupObject = std::make_shared<LineGroup2dLayerObject>(coordinateConverterHelper,
                                                                            lineGroupGraphicsObject,
                                                                            shader,
                                                                            is3d, compactVertices);

            TileGeometryCache::Key key{TileGeometryCache::Kind::Line, is3d, subdivision, capType, joinType, optimizeForDots,
                                       geometryParts[styleGroupIndex][subgroup]};
            key.lineVertical = vertical;
            key.lineTileMask = maskVertical;
            const bool hasMetrics = std::static_pointer_cast<LineVectorLayerDescription>(description)->style.requiresLineMetrics();
            std::vector<std::tuple<std::vector<Vec3D>, int>> renderLines;
            std::optional<LineGeometryBuilder::Mesh<SimpleLineVertex3d>> compactMesh;
            std::optional<LineGeometryBuilder::Mesh<PackedLineVertex3d>> fullMesh;
            std::vector<std::vector<bool>> ownedSegments;
            const auto convertLines = [&] {
                const auto &bounds = tileInfo.tileInfo.bounds;
                if (!maskVertical) {
                    return lineGroupObject->convertLines(lineSubGroup, bounds.topLeft.systemIdentifier, origin);
                }
                auto splitLines = lineSubGroup;
                ownedSegments.reserve(splitLines.size());
                for (auto &line : splitLines) {
                    ownedSegments.push_back(splitVerticalLineAtTileEdges(std::get<0>(line), bounds));
                }
                return lineGroupObject->convertLines(splitLines, bounds.topLeft.systemIdentifier, origin);
            };
            if (hasMetrics) {
                renderLines = convertLines();
                for (size_t i = 0; i < lineSubGroup.size(); ++i) {
                    const auto &part = geometryParts[styleGroupIndex][subgroup][i];
                    const auto &source = part.source->getLineCoordinates()[part.part];
                    const auto &progress = part.source->lineProgress[part.part];
                    std::vector<double> subdividedProgress;
                    if (is3d) {
                        const double maxLength = std::abs(tileInfo.tileInfo.bounds.bottomRight.x - tileInfo.tileInfo.bounds.topLeft.x) / subdivision;
                        LineHelper::subdividePolyline(source, maxLength, &progress, &subdividedProgress);
                    }
                    const auto &metrics = is3d ? subdividedProgress : progress;
                    const auto conversion = LineGeometryBuilder::progressConversion(
                        std::get<0>(renderLines[i]), metrics.at(part.begin), metrics.at(part.end - 1));
                    auto &style = reusableLineStyles[styleGroupIndex][std::get<1>(lineSubGroup[i])];
                    style.progressStart = conversion.x;
                    style.progressScale = conversion.y;
                }
            }
            auto geometry = geometryCache->getOrCreate(key, [&] {
                if (vertical) {
                    if (renderLines.empty())
                        renderLines = convertLines();
                    const auto *mask = maskVertical ? &ownedSegments : nullptr;
                    if (compactVertices)
                        LineGeometryBuilder::upload(lineGroupGraphicsObject, LineGeometryBuilder::buildVerticalMesh<SimpleLineVertex3d>(
                            renderLines, origin, capType, optimizeForDots, mask), origin, true);
                    else
                        LineGeometryBuilder::upload(lineGroupGraphicsObject, LineGeometryBuilder::buildVerticalMesh<PackedLineVertex3d>(
                            renderLines, origin, capType, optimizeForDots, mask), origin, true);
                } else if (prepareDisplacedGeometry) {
                    if (renderLines.empty()) {
                        renderLines = lineGroupObject->convertLines(lineSubGroup, tileInfo.tileInfo.bounds.topLeft.systemIdentifier, origin);
                    }
                    // Keep the CPU mesh for refinement. Uploading a copy is much
                    // cheaper than converting coordinates and tessellating twice.
                    if (compactVertices) {
                        compactMesh = LineGeometryBuilder::buildMesh<SimpleLineVertex3d>(
                            renderLines, origin, capType, joinType, true, optimizeForDots);
                        LineGeometryBuilder::upload(lineGroupGraphicsObject, *compactMesh, origin, true);
                    } else {
                        fullMesh = LineGeometryBuilder::buildMesh<PackedLineVertex3d>(
                            renderLines, origin, capType, joinType, true, optimizeForDots);
                        LineGeometryBuilder::upload(lineGroupGraphicsObject, *fullMesh, origin, true);
                    }
                } else if (hasMetrics) {
                    if (is3d) {
                        LineGeometryBuilder::buildLines<PackedLineVertex3d>(
                            lineGroupGraphicsObject, renderLines, origin, capType, joinType, true, optimizeForDots);
                    } else {
                        LineGeometryBuilder::buildLines<PackedLineVertex>(
                            lineGroupGraphicsObject, renderLines, origin, capType, joinType, false, optimizeForDots);
                    }
                } else {
                    lineGroupObject->setLines(lineSubGroup, tileInfo.tileInfo.bounds.topLeft.systemIdentifier, origin, capType, joinType, optimizeForDots);
                }
                return lineGroupGraphicsObject->getGeometry();
            });
            if (geometry) lineGroupObject->setGeometry(geometry);

            if (prepareDisplacedGeometry && geometry) {
                key.lineWidthSubdivision = DISPLACED_LINE_SUBDIVISION_FACTOR;
                // Keep the existing longitudinal density; height-field updates and
                // activation must not tessellate on the graphics queue.
                auto displacedGeometry = geometryCache->getOrCreate(key, [&] {
                    if (renderLines.empty()) {
                        renderLines = lineGroupObject->convertLines(lineSubGroup, tileInfo.tileInfo.bounds.topLeft.systemIdentifier, origin);
                    }
                    auto refine = [&](auto mesh) -> std::shared_ptr<IndexedGeometryInterface> {
                        const auto originalIndices = mesh.indices.size();
                        LineGeometryBuilder::subdivide(mesh, origin, DISPLACED_LINE_SUBDIVISION_FACTOR);
                        if (mesh.indices.size() == originalIndices) return geometry;
                        LineGeometryBuilder::upload(lineGroupGraphicsObject, std::move(mesh), origin, true);
                        return lineGroupGraphicsObject->getGeometry();
                    };
                    if (compactVertices) {
                        return refine(compactMesh ? std::move(*compactMesh) :
                            LineGeometryBuilder::buildMesh<SimpleLineVertex3d>(renderLines, origin, capType, joinType, true, optimizeForDots));
                    }
                    return refine(fullMesh ? std::move(*fullMesh) :
                        LineGeometryBuilder::buildMesh<PackedLineVertex3d>(renderLines, origin, capType, joinType, true, optimizeForDots));
                });
                lineGroupObject->setDisplacedGeometry(displacedGeometry);
                // Preparing/uploading a refined resource must not activate it before
                // elevation is attached; also restore the base after allocation failure.
                lineGroupObject->setGeometry(geometry);
            }

            lineGroupObjects.push_back(lineGroupObject);
            newGraphicObjects.push_back(lineGroupGraphicsObject->asGraphicsObject());
        }
    }

    lines = lineGroupObjects;

    std::vector<std::shared_ptr<RenderObjectInterface>> newRenderObjects;
    for (auto const &object : lines) {
        for (const auto &config : object->getRenderConfig()) {
            newRenderObjects.push_back(std::make_shared<RenderObject>(config->getGraphicsObject(), config->getMaskingObject()));
        }
    }
    renderObjects = newRenderObjects;
    renderMeshSegments = meshSegments;

#ifdef __APPLE__
    setupLines(newGraphicObjects);
#else
    auto selfActor = WeakActor(mailbox, weak_from_this());
    selfActor.message(MailboxExecutionEnvironment::graphics, MFN(&Tiled2dMapVectorLineTile::setupLines), newGraphicObjects);
#endif

}

void Tiled2dMapVectorLineTile::setupLines(const std::vector<std::shared_ptr<GraphicsObjectInterface>> &newLineGraphicsObjects) {
    auto mapInterface = this->mapInterface.lock();
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }

    // Geometry may have been built after the last terrain notification.
    if (auto layer = vectorLayer.lock()) {
        if (auto field = layer->getTerrainHeightField()) {
            terrainDisplacement = field->terrainDisplacementFor(tileInfo.tileInfo.bounds, renderMeshSegments);
        }
    }
    // Select the active geometry before uploading buffers that would be replaced.
    applyElevation();

    for (auto const &line: newLineGraphicsObjects) {
        if (!line->isReady()) line->setup(renderingContext);
    }

    auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
    tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
}

void Tiled2dMapVectorLineTile::updateTerrainDisplacement(std::optional<bool> draped) {
    // A tile built without terrain has neither the terrain density nor the displaced mesh. Rebuild it
    // on the tile worker once a terrain source is attached; it keeps its flat geometry until then.
    if (!builtWithElevation && lastTileData) {
        auto map = mapInterface.lock();
        auto layer = vectorLayer.lock();
        if (map && map->is3d() && layer && layer->getElevationProvider()) {
            builtWithElevation = true;
            auto selfActor = WeakActor<Tiled2dMapVectorLineTile>(mailbox, weak_from_this());
            selfActor.message(MFN(&Tiled2dMapVectorLineTile::rebuildGeometry), lastTileData);
        }
    }
    // A line loaded before the terrain source has only two subdivisions. Never
    // apply the density estimate of a subsequently registered terrain source.
    if (draped.value_or(false) && renderMeshSegments > 0) {
        if (auto layer = vectorLayer.lock()) {
            if (auto field = layer->getTerrainHeightField()) {
                draped = field->terrainDisplacementFor(tileInfo.tileInfo.bounds, renderMeshSegments);
            }
        }
    }
    terrainDisplacement = draped;
    applyElevation();
}

void Tiled2dMapVectorLineTile::applyElevation() {
    auto map = mapInterface.lock();
    auto context = map ? map->getRenderingContext() : nullptr;
    if (!context || !terrainDisplacement) {
        return;
    }
    for (auto const &line : lines) {
        line->setTerrainDisplacement(*terrainDisplacement, 0.0f, context);
    }
}


std::vector<std::shared_ptr<RenderObjectInterface>> Tiled2dMapVectorLineTile::generateRenderObjects() {
    return renderObjects;
}

bool Tiled2dMapVectorLineTile::onClickConfirmed(const Vec2F &posScreen) {
    const auto mapInterface = this->mapInterface.lock();
    const auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!camera) {
        return false;
    }

    auto point = camera->coordFromScreenPosition(posScreen);
    return performClick(point);
}

bool Tiled2dMapVectorLineTile::performClick(const Coord &coord) {
    const auto mapInterface = this->mapInterface.lock();
    const auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    const auto coordinateConverter = mapInterface ? mapInterface->getCoordinateConverterHelper() : nullptr;
    auto strongSelectionDelegate = selectionDelegate.lock();
    auto strongVectorLayer = vectorLayer.lock();
    if (!camera || !strongSelectionDelegate || !coordinateConverter || !strongVectorLayer) {
        return false;
    }

    double zoomIdentifier = layerConfig->getZoomIdentifier(camera->getZoom());

    auto lineDescription = std::static_pointer_cast<LineVectorLayerDescription>(description);
    const StringInterner& stringTable = strongVectorLayer->getStringInterner();
    
    std::vector<VectorLayerFeatureInfo> featureInfos;
    for (auto const &[lineCoordinateVector, featureContext]: hitDetection) {
        for (auto const &coordinates: lineCoordinateVector) {
            auto lineWidth = lineDescription->style.getLineRenderedWidth(EvaluationContext(zoomIdentifier, dpFactor, featureContext, featureStateManager));
            lineWidth *= selectionSizeFactor;
            auto lineWidthInMapUnits = camera->mapUnitsFromPixels(lineWidth);
            if (LineHelper::pointWithin(coordinates, coord, tileInfo.tileInfo.bounds.topLeft.systemIdentifier, lineWidthInMapUnits, coordinateConverter)) {
                if (multiselect) {
                    featureInfos.push_back(featureContext->getFeatureInfo(stringTable));
                } else if (strongSelectionDelegate->didSelectFeature(featureContext->getFeatureInfo(stringTable), description->identifier, coord)) {
                    return true;
                }
            }
        }
    }

    if (multiselect && !featureInfos.empty()) {
        return strongSelectionDelegate->didMultiSelectLayerFeatures(featureInfos, description->identifier, coord);
    }

    return false;
}
