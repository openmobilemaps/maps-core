#include "ExtrusionTileCoverage.h"
/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorSourceTileDataManager.h"
#include "Tiled2dMapVectorRasterTile.h"
#include "Tiled2dMapVectorPolygonTile.h"
#include "Tiled2dMapVectorPolygonExtrusionTile.h"
#include "Tiled2dMapVectorPolygonPatternTile.h"
#include "Tiled2dMapVectorLineTile.h"
#include "Tiled2dMapVectorCircleTile.h"
#include "Tiled2dMapVectorLayer.h"
#include "RenderPass.h"
#include "PerformanceLogger.h"
#include "TessellationSettings.h"
#include "TileSphereSubdivision.h"

#include <algorithm>

bool Tiled2dMapVectorSourceTileDataManager::update() {
    bool requiresInvalidate = false;
    bool translucencyChanged = false;
    bool rasterMaskVisibilityChanged = false;

    if (!noPendingUpdateMasks.test_and_set()) {
        updateMaskObjects();
    }

    for (const auto &[tileInfo, subTiles] : tiles) {
        const auto tileState = tileStateMap.find(tileInfo);

        if (tilesReady.count(tileInfo) == 0) {
            // Tile is not ready
            continue;
        }

        if (tileState == tileStateMap.end() || tileState->second == TileState::CACHED) {
            // Tile is in cached state
            continue;
        }

        const auto groups = tileRenderObjectsMap.find(tileInfo);
        for (const auto &[index, identifier, tile]: subTiles) {
            PERF_LOG_START(identifier + "_update");
            const auto [updateResult, translucentFill] = tile.syncAccess([](auto t) {
                const bool updated = t->update();
                return std::pair{updated, t->hasTranslucentFill()};
            });
            requiresInvalidate |= updateResult;
            if (groups != tileRenderObjectsMap.end() && mapDescription->layers[index]->getType() == VectorLayerType::polygon) {
                rasterMaskVisibilityChanged |= updateResult && mapDescription->layers[index]->isRasterMask;
                for (auto &group : groups->second) {
                    if (group.layerIndex == index && group.translucentFill != translucentFill) {
                        group.translucentFill = translucentFill;
                        translucencyChanged = true;
                    }
                }
            }
            PERF_LOG_END(identifier + "_update");
        }
    }

    if (rasterMaskVisibilityChanged || (translucencyChanged && heightField && heightField->hasContent())) {
        invalidateRenderPasses();
        requiresInvalidate = true;
    }
    return requiresInvalidate;
}

void Tiled2dMapVectorSourceTileDataManager::invalidateRenderPasses() {
    if (!renderPassesDirty.exchange(true)) {
        if (auto map = mapInterface.lock()) map->invalidate();
    }
}

void Tiled2dMapVectorSourceTileDataManager::flushRenderPasses() {
    if (renderPassesDirty.exchange(false)) pregenerateRenderPasses();
}

void Tiled2dMapVectorSourceTileDataManager::pregenerateRenderPasses() {
    std::vector<std::shared_ptr<Tiled2dMapVectorLayer::TileRenderDescription>> renderDescriptions;
    bool maskTile = layerConfig->getZoomInfo().maskTile;
    // The vector layer uses this set to delay masked raster tiles until their mask source
    // covers the same tile area.
    std::unordered_set<Tiled2dMapTileInfo> readyTiles;
    for (const auto &[tile, state] : tileStateMap) {
        if (tilesReady.count(tile) == 0) {
            continue;
        }
        if (state != TileState::VISIBLE) {
            continue;
        }
        if (tileMaskMap.find(tile) == tileMaskMap.end() && maskTile) {
            continue;
        }
        readyTiles.insert(tile.tileInfo);
    }

    const auto map = mapInterface.lock();
    const bool maskRaisedLines = maskTile && map && map->is3d();
    const auto usesVerticalLineMask = [maskRaisedLines](const auto &layer) {
        return maskRaisedLines && layer->getType() == VectorLayerType::line &&
               std::static_pointer_cast<LineVectorLayerDescription>(layer)->style.lineVertical;
    };
    const bool hasExtrusions = std::any_of(mapDescription->layers.begin(), mapDescription->layers.end(), [](const auto &layer) {
        return layer->getType() == VectorLayerType::polygonExtrusion;
    });
    const auto extrusionTiles = hasExtrusions ? selectExtrusionTileCoverage(readyTiles) : std::unordered_set<Tiled2dMapTileInfo>{};
    std::unordered_map<int32_t, std::vector<std::shared_ptr<Tiled2dMapVectorLayer::TileRenderDescription>>> verticalLineDescriptions;

    struct FillCoverageCandidates {
        bool translucent = false;
        std::vector<std::shared_ptr<Tiled2dMapVectorLayer::TileRenderDescription>> descriptions;
    };
    std::unordered_map<int32_t, FillCoverageCandidates> fillCoverageCandidates;
    for (const auto &[tile, subTiles] : tileRenderObjectsMap) {
        if (tilesReady.count(tile) == 0) {
            // Tile is not ready
            continue;
        }

        const auto tileState = tileStateMap.find(tile);
        if (tileState == tileStateMap.end() || tileState->second != TileState::VISIBLE) {
            // Tile is not visible or the mask is not yet ready
            continue;
        }

        const auto tileMaskWrapper = tileMaskMap.find(tile);
        for (const auto &subTile: subTiles) {
            const auto layerIndex = subTile.layerIndex;
            const auto &layerDescription = mapDescription->layers[layerIndex];
            const auto type = layerDescription->getType();
            const bool checkTerrainDisplacement = subTile.meshSegments && heightField && heightField->hasContent() &&
                                                  type != VectorLayerType::circle;
            const bool terrainDisplaced = checkTerrainDisplacement && drawsDisplaced(tile.tileInfo.bounds, subTile);
            // Check each tile's own geometry; the shared stencil mask is checked separately.
            if (checkTerrainDisplacement && !terrainDisplaced) {
                continue;
            }
            const bool usesDisplacedRasterGeometryMask =
#if defined(__APPLE__) && HARDWARE_TESSELLATION_SUPPORTED
                elevationProvider && layerDescription->getType() == VectorLayerType::raster;
#else
                false;
#endif
            const bool extruded = type == VectorLayerType::polygonExtrusion;
            const bool usesLineGeometryMask = usesVerticalLineMask(layerDescription);
            if (extruded && extrusionTiles.count(tile.tileInfo) == 0) continue;
            const bool shouldMaskLayer = !extruded && !usesLineGeometryMask && maskTile && layerDescription->getType() != VectorLayerType::circle &&
                                         !usesDisplacedRasterGeometryMask;
            if (shouldMaskLayer && tileMaskWrapper == tileMaskMap.end()) {
                // There is no mask for this tile yet.
                continue;
            }

            if (shouldMaskLayer && heightField && heightField->hasContent() &&
                !heightField->isDraped(tile.tileInfo.bounds, tileMaskWrapper->second.getMeshSegments())) {
                // A replacement mask may still be waiting for graphics setup.
                continue;
            }

            const std::shared_ptr<MaskingObjectInterface> &mask =
                shouldMaskLayer ? tileMaskWrapper->second.getGraphicsMaskObject() : nullptr;
            assert(!mask || mask->asGraphicsObject()->isReady());
            const bool modifiesMask = modifyingMaskLayers.find(layerIndex) != modifyingMaskLayers.end();
            const bool selfMasked = selfMaskedLayers.find(layerIndex) != selfMaskedLayers.end();
            const auto optRenderPassIndex = layerDescription->renderPassIndex;
            const int32_t renderPassIndex = optRenderPassIndex ? *optRenderPassIndex : 0;
            auto renderDescription = std::make_shared<Tiled2dMapVectorLayer::TileRenderDescription>(
                Tiled2dMapVectorLayer::TileRenderDescription{subTile.renderIndex, sourceHash, subTile.renderObjects,
                                                             mask, modifiesMask, selfMasked, renderPassIndex,
                                                             layerDescription->renderPassStencilOptions, tile,
                                                             *layerDescription});
            const bool useCoverage = type == VectorLayerType::polygon && terrainDisplaced &&
                std::static_pointer_cast<PolygonVectorLayerDescription>(layerDescription)->singleCoverage;
            if (useCoverage && !layerDescription->renderPassStencilOptions.write.isEnabled()) {
                auto &candidates = fillCoverageCandidates[layerIndex];
                candidates.translucent |= subTile.translucentFill && !subTile.renderObjects.empty();
                candidates.descriptions.push_back(renderDescription);
            }
            if (usesLineGeometryMask) {
                verticalLineDescriptions[layerIndex].push_back(std::move(renderDescription));
            } else {
                renderDescriptions.push_back(std::move(renderDescription));
            }
        }
    }
    // A style layer can mix opaque and translucent features across tiles. Use
    // one coverage scope for the whole layer whenever any drawable tile needs it.
    for (const auto &[layerIndex, candidates] : fillCoverageCandidates) {
        if (candidates.translucent) {
            const auto coverage = std::make_shared<RenderPassCoverage>();
            for (const auto &description : candidates.descriptions) {
                description->coverage = coverage;
            }
        }
    }
    // Vertical ribbons use centerline ownership rather than a ground stencil.
    // Pick a nonoverlapping cover from tiles that can actually draw this layer,
    // so a fallback parent cannot blend with its children or hide a ready child
    // when the parent itself is incompatible with the terrain field.
    for (auto &[layerIndex, candidates] : verticalLineDescriptions) {
        std::unordered_set<Tiled2dMapTileInfo> drawableTiles;
        for (const auto &candidate : candidates) {
            if (!candidate->renderObjects.empty()) drawableTiles.insert(candidate->tileInfo);
        }
        const auto coverage = selectExtrusionTileCoverage(drawableTiles);
        for (auto &candidate : candidates) {
            if (coverage.count(candidate->tileInfo) != 0) renderDescriptions.push_back(std::move(candidate));
        }
    }
    vectorLayer.syncAccess([source = this->source, &renderDescriptions, readyTiles = std::move(readyTiles)](const auto &layer){
        if(auto strong = layer.lock()) {
            strong->onRenderPassUpdate(source, false, renderDescriptions, readyTiles);
        }
    });
}

void Tiled2dMapVectorSourceTileDataManager::pause() {
    for (const auto &tileMask: tileMaskMap) {
        if (tileMask.second.getGraphicsObject()) {
            tileMask.second.getGraphicsObject()->pause();
        }
    }

    for (const auto &[tileInfo, subTiles] : tiles) {
        for (const auto &[index, identifier, tile]: subTiles) {
            tile.syncAccess([](const auto &tile) {
                tile->pause();
            });
        }
    }

    tilesReady.clear();
    tilesReadyControlSet.clear();
    tileRenderObjectsMap.clear();
}

void Tiled2dMapVectorSourceTileDataManager::resume() {
    auto mapInterface = this->mapInterface.lock();
    const auto &context = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!context) {
        return;
    }

    for (const auto &tileMask: tileMaskMap) {
        if (tileMask.second.getGraphicsObject() && !tileMask.second.getGraphicsObject()->isReady()) {
            tileMask.second.getGraphicsObject()->resume(context);
        }
    }

    for (const auto &[tileInfo, subTiles] : tiles) {
        if (tilesReadyControlSet.count(tileInfo) > 0 || tilesReady.count(tileInfo) > 0) {
            continue;
        }

        std::unordered_set<int32_t> controlSet = {};
        for (const auto &[index, identifier, tile]: subTiles) {
            controlSet.insert(index);
            tile.syncAccess([](const auto &tile) {
                tile->resume();
            });
        }

        tilesReadyControlSet[tileInfo] = controlSet;
    }
}

void Tiled2dMapVectorSourceTileDataManager::setup() {
    auto mapInterface = this->mapInterface.lock();
    const auto &context = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!context) {
        return;
    }

    for (const auto &tileMask: tileMaskMap) {
        if (tileMask.second.getGraphicsObject() && !tileMask.second.getGraphicsObject()->isReady()) {
            tileMask.second.getGraphicsObject()->setup(context);
        }
    }

    for (const auto &[tileInfo, subTiles] : tiles) {
        if (tilesReadyControlSet.count(tileInfo) > 0 || tilesReady.count(tileInfo) > 0) {
            continue;
        }

        std::unordered_set<int32_t> controlSet = {};
        for (const auto &[index, identifier, tile]: subTiles) {
            controlSet.insert(index);
            tile.syncAccess([](const auto &tile) {
                tile->setup();
            });
        }

        tilesReadyControlSet[tileInfo] = controlSet;
    }
}

void Tiled2dMapVectorSourceTileDataManager::clear() {
    for (const auto &tileMask: tileMaskMap) {
        if (tileMask.second.getGraphicsObject()) {
            tileMask.second.getGraphicsObject()->clear();
        }
    }

    for (const auto &[tileInfo, subTiles] : tiles) {
        for (const auto &[index, identifier, tile]: subTiles) {
            tile.syncAccess([](const auto &tile) {
                tile->clear();
            });
        }
    }

    tilesReady.clear();
    tilesReadyControlSet.clear();
    tileRenderObjectsMap.clear();
    renderPassesDirty = false;
}

void Tiled2dMapVectorSourceTileDataManager::setAlpha(float alpha) {
    this->alpha = alpha;
    for (const auto &[tileInfo, subTiles] : tiles) {
        for (const auto &[index, identifier, tile]: subTiles) {
            tile.message(MFN(&Tiled2dMapVectorTile::setAlpha), alpha);
        }
    }
}

void Tiled2dMapVectorSourceTileDataManager::setSelectionDelegate(const std::weak_ptr<Tiled2dMapVectorLayerSelectionCallbackInterface> &selectionDelegate) {
    Tiled2dMapVectorSourceDataManager::setSelectionDelegate(selectionDelegate);
    for (const auto &[tileInfo, subTiles] : tiles) {
        for (const auto &[index, identifier, tile] : subTiles) {
            tile.message(MFN(&Tiled2dMapVectorTile::setSelectionDelegate), selectionDelegate);
        }
    }
}

void Tiled2dMapVectorSourceTileDataManager::updateMaskObjects() {
    auto mapInterface = this->mapInterface.lock();
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) return;

    {
        std::lock_guard<std::recursive_mutex> updateLock(updateMutex);

        for (const auto &[tile, state]: tileStateUpdates) {
            tileStateMap[tile] = state;
        }

        tileStateUpdates.clear();

        for (const auto &[tileInfo, wrapper]: tileMasksToSetup) {
            wrapper.getGraphicsObject()->setup(renderingContext);
            applyTerrainDisplacementToMask(tileInfo, wrapper);

            std::shared_ptr<GraphicsObjectInterface> toClear = nullptr;
            auto it = tileMaskMap.find(tileInfo);
            if (it != tileMaskMap.end()) {
                auto obj = it->second.getGraphicsMaskObject();
                toClear = obj ? obj->asGraphicsObject() : nullptr;
                it->second = wrapper;
            } else {
                tileMaskMap[tileInfo] = wrapper;
            }

            if (toClear) {
                toClear->clear();
            }
        }
        tileMasksToSetup.clear();

        for (const auto &tileToRemove: tilesToRemove) {
            auto tilesVectorIt = tiles.find(tileToRemove);
            if (tilesVectorIt != tiles.end()) {
                for (const auto &[index, identifier, tile] : tilesVectorIt->second) { // Access the value directly
                    tile.unsafe()->clear();
                }
                tiles.erase(tilesVectorIt); // Use the iterator to erase directly
            }

            tileStateMap.erase(tileToRemove);
            geometryCaches.erase(tileToRemove);

            auto maskIt = tileMaskMap.find(tileToRemove);
            if (maskIt != tileMaskMap.end()) {
                const auto &object = maskIt->second.getGraphicsMaskObject()->asGraphicsObject();
                object->clear();

                tileMaskMap.erase(maskIt);
            }

            tilesReady.erase(tileToRemove);
            tilesReadyControlSet.erase(tileToRemove);
            tileRenderObjectsMap.erase(tileToRemove);
        }

        std::unordered_set<Tiled2dMapVersionedTileInfo> localToRemove = std::unordered_set(tilesToRemove);
        tilesToRemove.clear();
        readyManager.syncAccess([localToRemove](auto manager) {
            manager->remove(localToRemove);
        });
    }

    for (const auto &tile : tiles) {
        finishTileSetup(tile.first);
    }

    invalidateRenderPasses();
}

Actor<Tiled2dMapVectorTile> Tiled2dMapVectorSourceTileDataManager::createTileActor(const Tiled2dMapVersionedTileInfo &tileInfo,
                                                                                   const std::shared_ptr<VectorLayerDescription> &layerDescription) {
    Actor<Tiled2dMapVectorTile> actor;

    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return actor;
    }

    auto castedMe = std::static_pointer_cast<Tiled2dMapVectorLayerTileCallbackInterface>(shared_from_this());
    auto selfActor = WeakActor<Tiled2dMapVectorLayerTileCallbackInterface>(mailbox, castedMe);

    switch (layerDescription->getType()) {
        case VectorLayerType::background: {
            break;
        }
        case VectorLayerType::line: {
            auto mailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());

            auto lineActor = Actor<Tiled2dMapVectorLineTile>(mailbox, (std::weak_ptr<MapInterface>) mapInterface, vectorLayer.unsafe(), tileInfo,
                                                             selfActor,
                                                             std::static_pointer_cast<LineVectorLayerDescription>(layerDescription),
                                                             layerConfig,
                                                             featureStateManager);

            actor = lineActor.strongActor<Tiled2dMapVectorTile>();
            break;
        }
        case VectorLayerType::polygonExtrusion: {
            auto mailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
            auto extrusionActor = Actor<Tiled2dMapVectorPolygonExtrusionTile>(mailbox, (std::weak_ptr<MapInterface>) mapInterface,
                vectorLayer.unsafe(), tileInfo, selfActor,
                std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(layerDescription), layerConfig, featureStateManager, spriteData, spriteTexture);
            actor = extrusionActor.strongActor<Tiled2dMapVectorTile>();
            break;
        }
        case VectorLayerType::polygon: {
            auto mailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());

            auto polygonDescription = std::static_pointer_cast<PolygonVectorLayerDescription>(layerDescription);

            if (polygonDescription->style.hasPatternPotentially()) {
                auto polygonActor = Actor<Tiled2dMapVectorPolygonPatternTile>(mailbox, (std::weak_ptr<MapInterface>) mapInterface, vectorLayer.unsafe(),
                                                                           tileInfo, selfActor, polygonDescription, layerConfig,
                                                                           spriteData, spriteTexture,
                                                                              featureStateManager);
                actor = polygonActor.strongActor<Tiled2dMapVectorTile>();
            } else {
                auto polygonActor = Actor<Tiled2dMapVectorPolygonTile>(mailbox, (std::weak_ptr<MapInterface>) mapInterface, vectorLayer.unsafe(),
                                                                       tileInfo, selfActor, polygonDescription, layerConfig,
                                                                       featureStateManager);
                actor = polygonActor.strongActor<Tiled2dMapVectorTile>();
            }

            break;
        }
        case VectorLayerType::circle: {
            auto mailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());

            auto circleActor = Actor<Tiled2dMapVectorCircleTile>(mailbox, (std::weak_ptr<MapInterface>) mapInterface, vectorLayer.unsafe(),
                                                                 tileInfo, selfActor,
                                                                 std::static_pointer_cast<CircleVectorLayerDescription>(layerDescription),
                                                                 layerConfig,
                                                                 featureStateManager);

            actor = circleActor.strongActor<Tiled2dMapVectorTile>();
            break;
        }
        case VectorLayerType::symbol: {
            break;
        }
        case VectorLayerType::raster: {
            auto mailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());

            auto rasterActor = Actor<Tiled2dMapVectorRasterTile>(mailbox, (std::weak_ptr<MapInterface>) mapInterface, vectorLayer.unsafe(),
                                                                 tileInfo, selfActor,
                                                                 std::static_pointer_cast<RasterVectorLayerDescription>(
                                                                         layerDescription),
                                                                 layerConfig,
                                                                 featureStateManager);

            actor = rasterActor.strongActor<Tiled2dMapVectorTile>();
            break;
        }
        case VectorLayerType::custom: {
            break;
        }
    }
    if (actor) {
        actor.unsafe()->setAlpha(alpha);
        for (const auto &[spriteId, sprite] : sprites) {
            actor.unsafe()->setSpriteData(spriteId, sprite.first, sprite.second);
        }
        // Initialize the no-terrain case too: false means ready on the sphere, while nil
        // means an existing terrain field is still pending. Later changes arrive separately.
        actor.messagePrecisely(MailboxDuplicationStrategy::replaceNewest, MailboxExecutionEnvironment::graphics,
                               MFN(&Tiled2dMapVectorTile::refreshTerrainDisplacement));
    }
    if (actor) {
        std::lock_guard<std::recursive_mutex> updateLock(updateMutex);
        auto &cache = geometryCaches[tileInfo];
        if (!cache) {
            // Decide before actors upload: a dashed consumer must not duplicate
            // an otherwise identical mesh uploaded first by a solid consumer.
            std::set<std::string> fullLineSourceLayers;
            for (const auto &candidate : mapDescription->layers) {
                if (candidate->source == source && candidate->getType() == VectorLayerType::line &&
                    std::static_pointer_cast<LineVectorLayerDescription>(candidate)->style.usesLineDistance()) {
                    fullLineSourceLayers.insert(candidate->sourceLayer);
                }
            }
            cache = std::make_shared<TileGeometryCache>(std::move(fullLineSourceLayers));
        }
        actor.message(MFN(&Tiled2dMapVectorTile::setGeometryCache), cache);
    }

    return actor;
}

void Tiled2dMapVectorSourceTileDataManager::tileIsReady(const Tiled2dMapVersionedTileInfo &tile,
                                                        const std::string &layerIdentifier,
                                                        const WeakActor<Tiled2dMapVectorTile> &tileActor) {
    if (!tileActor) {
        return;
    }

    const auto &tilesIt = tiles.find(tile);
    if (tilesIt == tiles.end()) {
        return;
    }

    bool found = false;
    for (auto const &[index, string, actor]: tilesIt->second) {
        if (layerIdentifier == string && actor.unsafe() == tileActor.unsafe().lock()) {
            found = true;
            break;
        }
    }

    if (!found) {
        return;
    }

    // Paint-driven geometry changes can replace a ready tile's graphics objects.
    const bool wasReady = tilesReady.count(tile) > 0;

    const auto [renderObjectGroups, meshSegments, translucentFill, terrainDisplaced, awaitsTerrain] = tileActor.syncAccess([zoomIdentifier = tile.tileInfo.zoomIdentifier](const auto &t) {
        using RenderObjectGroups = std::vector<std::pair<int32_t, std::vector<std::shared_ptr<RenderObjectInterface>>>>;
        if (auto strongT = t.lock()) {
            const auto segments = strongT->getTerrainMeshSegments();
            if (auto rasterTile = std::dynamic_pointer_cast<Tiled2dMapVectorRasterTile>(strongT)) {
                return std::tuple{rasterTile->generateRenderObjectGroups(), std::optional{segments}, false,
                                  rasterTile->getReportedTerrainDisplacement(), rasterTile->awaitsTerrainDecision()};
            }
            return std::tuple{RenderObjectGroups{{zoomIdentifier, strongT->generateRenderObjects()}}, std::optional{segments},
                              strongT->hasTranslucentFill(), std::optional<bool>{}, false};
        }
        return std::tuple{RenderObjectGroups{}, std::optional<int32_t>{}, false, std::optional<bool>{}, false};
    });
    if (awaitsTerrain && !wasReady) {
        // An undecided raster tile would be hidden; keeping it unready lets the source keep the tiles it
        // replaces. The tile reports again once it knows whether it drapes.
        return;
    }

    int32_t layerIndex = layerNameIndexMap.at(layerIdentifier);

    bool isCompletelyReady = false;
    {
        const auto &tileControlSet = tilesReadyControlSet.find(tile);
        if (tileControlSet != tilesReadyControlSet.end()) {
            tileControlSet->second.erase(layerIndex);
            if (tileControlSet->second.empty()) {
                isCompletelyReady = true;
            }
        }
    }

    auto tileRenderObjects = tileRenderObjectsMap.find(tile);
    if (tileRenderObjects != tileRenderObjectsMap.end()) {
        if( !tileRenderObjects->second.empty()) {
            tileRenderObjects->second.erase(
                std::remove_if(tileRenderObjects->second.begin(), tileRenderObjects->second.end(),
                               [layerIndex](const auto &renderObjectGroup) {
                                   return renderObjectGroup.layerIndex == layerIndex;
                               }),
                tileRenderObjects->second.end());
        }

        for (const auto &[renderIndexSuffix, renderObjects] : renderObjectGroups) {
            tileRenderObjects->second.push_back({layerIndex, (layerIndex << 16) + renderIndexSuffix, renderObjects, meshSegments, translucentFill, terrainDisplaced});
        }
    } else {
        for (const auto &[renderIndexSuffix, renderObjects] : renderObjectGroups) {
            tileRenderObjectsMap[tile].push_back({layerIndex, (layerIndex << 16) + renderIndexSuffix, renderObjects, meshSegments, translucentFill, terrainDisplaced});
        }
    }

    if (wasReady) {
        invalidateRenderPasses();
        return;
    }
    if (!isCompletelyReady) return;

    finishTileSetup(tile);
}

void Tiled2dMapVectorSourceTileDataManager::finishTileSetup(const Tiled2dMapVersionedTileInfo &tile) {
    if (tilesReady.count(tile) > 0) {
        return;
    }

    const auto tileControlSet = tilesReadyControlSet.find(tile);
    const bool maskMissing = layerConfig->getZoomInfo().maskTile && tileMaskMap.count(tile) == 0;
    if (tiles.count(tile) == 0 || tileControlSet == tilesReadyControlSet.end() || !tileControlSet->second.empty() ||
        tileStateMap.count(tile) == 0 || maskMissing) {
        return;
    }

    tilesReady.insert(tile);
    tilesReadyControlSet.erase(tileControlSet);

    auto tileStateMapIt = tileStateMap.find(tile);
    if (tileStateMapIt != tileStateMap.end() && tileStateMapIt->second == TileState::VISIBLE) {
        invalidateRenderPasses();
        return;
    }

    onTileCompletelyReady(tile);
}

void Tiled2dMapVectorSourceTileDataManager::tileIsInteractable(const std::string &layerIdentifier) {
    interactableLayers.insert(layerIdentifier);
}

bool
Tiled2dMapVectorSourceTileDataManager::onClickUnconfirmed(const std::string &layer, const Vec2F &posScreen) {
    if (interactableLayers.empty() || interactableLayers.find(layer) == interactableLayers.end()) {
        return false;
    }
    for (const auto &[tileInfo, subTiles]: tiles) {
        const auto tileState = tileStateMap.find(tileInfo);
        if (tileState == tileStateMap.end() || tileState->second != TileState::VISIBLE) {
            continue;
        }
        for (auto rIter = subTiles.rbegin(); rIter != subTiles.rend(); rIter++) {
            if (std::get<1>(*rIter) != layer) {
                continue;
            }
            bool hit = std::get<2>(*rIter).syncAccess([posScreen](auto tile) {
                return tile->onClickUnconfirmed(posScreen);
            });
            if (hit) {
                return true;
            }
        }
    }
    return false;
}

bool
Tiled2dMapVectorSourceTileDataManager::onClickConfirmed(const std::string &layer, const Vec2F &posScreen) {
    if (interactableLayers.empty() || interactableLayers.find(layer) == interactableLayers.end()) {
        return false;
    }
    for (const auto &[tileInfo, subTiles]: tiles) {
        const auto tileState = tileStateMap.find(tileInfo);
        if (tileState == tileStateMap.end() || tileState->second != TileState::VISIBLE) {
            continue;
        }
        for (auto rIter = subTiles.rbegin(); rIter != subTiles.rend(); rIter++) {
            if (std::get<1>(*rIter) != layer) {
                continue;
            }
            bool hit = std::get<2>(*rIter).syncAccess([posScreen](auto tile) {
                return tile->onClickConfirmed(posScreen);
            });
            if (hit) {
                return true;
            }
        }
    }
    return false;
}

bool Tiled2dMapVectorSourceTileDataManager::performClick(const std::string &layer, const Coord &coord) {
    if (interactableLayers.empty() || interactableLayers.find(layer) == interactableLayers.end()) {
        return false;
    }
    for (const auto &[tileInfo, subTiles]: tiles) {
        const auto tileState = tileStateMap.find(tileInfo);
        if (tileState == tileStateMap.end() || tileState->second != TileState::VISIBLE) {
            continue;
        }
        for (auto rIter = subTiles.rbegin(); rIter != subTiles.rend(); rIter++) {
            if (std::get<1>(*rIter) != layer) {
                continue;
            }
            bool hit = std::get<2>(*rIter).syncAccess([coord](auto tile) {
                return tile->performClick(coord);
            });
            if (hit) {
                return true;
            }
        }
    }
    return false;
}


bool Tiled2dMapVectorSourceTileDataManager::onDoubleClick(const std::string &layer, const Vec2F &posScreen) {
    if (interactableLayers.empty() || interactableLayers.find(layer) == interactableLayers.end()) {
        return false;
    }
    for (const auto &[tileInfo, subTiles]: tiles) {
        const auto tileState = tileStateMap.find(tileInfo);
        if (tileState == tileStateMap.end() || tileState->second != TileState::VISIBLE) {
            continue;
        }
        for (auto rIter = subTiles.rbegin(); rIter != subTiles.rend(); rIter++) {
            if (std::get<1>(*rIter) != layer) {
                continue;
            }
            bool hit = std::get<2>(*rIter).syncAccess([posScreen](auto tile) {
                return tile->onDoubleClick(posScreen);
            });
            if (hit) {
                return true;
            }
        }
    }
    return false;
}

bool Tiled2dMapVectorSourceTileDataManager::onLongPress(const std::string &layer, const Vec2F &posScreen) {
    if (interactableLayers.empty() || interactableLayers.find(layer) == interactableLayers.end()) {
        return false;
    }
    for (const auto &[tileInfo, subTiles]: tiles) {
        const auto tileState = tileStateMap.find(tileInfo);
        if (tileState == tileStateMap.end() || tileState->second != TileState::VISIBLE) {
            continue;
        }
        for (auto rIter = subTiles.rbegin(); rIter != subTiles.rend(); rIter++) {
            if (std::get<1>(*rIter) != layer) {
                continue;
            }
            bool hit = std::get<2>(*rIter).syncAccess([posScreen](auto tile) {
                return tile->onLongPress(posScreen);
            });
            if (hit) {
                return true;
            }
        }
    }
    return false;
}

bool Tiled2dMapVectorSourceTileDataManager::onTwoFingerClick(const std::string &layer, const Vec2F &posScreen1,
                                                             const Vec2F &posScreen2) {
    if (interactableLayers.empty() || interactableLayers.find(layer) == interactableLayers.end()) {
        return false;
    }
    for (const auto &[tileInfo, subTiles]: tiles) {
        const auto tileState = tileStateMap.find(tileInfo);
        if (tileState == tileStateMap.end() || tileState->second != TileState::VISIBLE) {
            continue;
        }
        for (auto rIter = subTiles.rbegin(); rIter != subTiles.rend(); rIter++) {
            if (std::get<1>(*rIter) != layer) {
                continue;
            }
            bool hit = std::get<2>(*rIter).syncAccess([&posScreen1, &posScreen2](auto tile) {
                return tile->onTwoFingerClick(posScreen1, posScreen2);
            });
            if (hit) {
                return true;
            }
        }
    }
    return false;
}

void Tiled2dMapVectorSourceTileDataManager::clearTouch() {
    if (interactableLayers.empty()) {
        return;
    }
    for (const auto &[tileInfo, subTiles]: tiles) {
        const auto tileState = tileStateMap.find(tileInfo);
        if (tileState == tileStateMap.end() || tileState->second != TileState::VISIBLE) {
            continue;
        }
        for (auto rIter = subTiles.rbegin(); rIter != subTiles.rend(); rIter++) {
            std::get<2>(*rIter).message(MFN(&Tiled2dMapVectorTile::clearTouch));
        }

    }
}

void Tiled2dMapVectorSourceTileDataManager::setSprites(std::string spriteId, std::shared_ptr<SpriteData> spriteData,
        std::shared_ptr<TextureHolderInterface> spriteTexture) {
    const auto cached = sprites.find(spriteId);
    if (cached != sprites.end() && cached->second.first == spriteData && cached->second.second == spriteTexture) {
        return;
    }
    sprites[spriteId] = {spriteData, spriteTexture};

    // Keep existing polygon/background pattern behavior tied to the default sheet.
    if (spriteId == "default") {
        this->spriteData = spriteData;
        this->spriteTexture = spriteTexture;
    }

    if (!tiles.empty()) {
        auto selfActor = WeakActor(mailbox, weak_from_this());
        selfActor.message(MFN(&Tiled2dMapVectorSourceTileDataManager::setupExistingTilesWithSprite),
                          std::move(spriteId), std::move(spriteData), std::move(spriteTexture));
    }
}

void Tiled2dMapVectorSourceTileDataManager::setupExistingTilesWithSprite(const std::string &spriteId,
        const std::shared_ptr<SpriteData> &spriteData, const std::shared_ptr<TextureHolderInterface> &spriteTexture) {
    const auto cached = sprites.find(spriteId);
    if (cached == sprites.end() || cached->second.first != spriteData || cached->second.second != spriteTexture) {
        return;
    }

    for (const auto &[tile, subTiles] : tiles) {
        for (const auto &[index, string, actor]: subTiles) {
            actor.message(MailboxExecutionEnvironment::graphics, MFN(&Tiled2dMapVectorTile::setSpriteData),
                          spriteId, spriteData, spriteTexture);
        }
    }

    invalidateRenderPasses();
}

std::optional<bool> Tiled2dMapVectorSourceTileDataManager::terrainDisplacementFor(const ::RectCoord &bounds, int32_t meshSegments) const {
    if (!heightField) return false;
    return heightField->terrainDisplacementFor(bounds, meshSegments);
}

bool Tiled2dMapVectorSourceTileDataManager::drawsDisplaced(const ::RectCoord &bounds, const TileRenderObjectGroup &group) const {
    if (!heightField || !group.meshSegments) return false;
    // A raster tile refines its mesh only after the height field announces a finer DEM. Checking its
    // older, coarser mesh against the new field would hide the tile for a few frames and open holes
    // in the terrain, so raster tiles are drawn by their own decision while the field covers them.
    if (group.terrainDisplaced) return *group.terrainDisplaced && heightField->hasCoverage(bounds);
    return terrainDisplacementFor(bounds, *group.meshSegments).value_or(false);
}

int Tiled2dMapVectorSourceTileDataManager::maskSubdivisionFactorFor(const Tiled2dMapTileInfo &tile) const {
    if (!heightField) {
        // undisplaced masks only follow the sphere
        const auto map = mapInterface.lock();
        if (!map) return POLYGON_MASK_SUBDIVISION_FACTOR;
        return tileSphereSubdivisionFactor(map, layerConfig, tile, POLYGON_MASK_SUBDIVISION_FACTOR);
    }
    if (layerConfig->getZoomInfo().maskTile && heightField && heightField->hasContent()) {
        for (int factor = POLYGON_MASK_SUBDIVISION_FACTOR; factor <= TERRAIN_MASK_MAX_SUBDIVISION_FACTOR; ++factor) {
            if (heightField->isDraped(tile.bounds, 1 << factor)) return factor;
        }
    }
    // Missing coverage or geometry beyond the refinement budget remains undrawable.
    return POLYGON_MASK_SUBDIVISION_FACTOR;
}

bool Tiled2dMapVectorSourceTileDataManager::terrainMasksNeedUpdate() {
    const auto map = mapInterface.lock();
    if (!map || !map->is3d()) return false;
    std::lock_guard<std::recursive_mutex> updateLock(updateMutex);
    const auto needsUpdate = [&](const auto &entry) {
        return entry.second.getMeshSegments() != (1 << maskSubdivisionFactorFor(entry.first.tileInfo));
    };
    return std::any_of(tileMasksToSetup.begin(), tileMasksToSetup.end(), needsUpdate) ||
        std::any_of(tileMaskMap.begin(), tileMaskMap.end(), [&](const auto &entry) {
            return tileMasksToSetup.count(entry.first) == 0 && needsUpdate(entry);
        });
}

void Tiled2dMapVectorSourceTileDataManager::onTerrainDisplacementChanged() {
    for (const auto &[tile, subTiles] : tiles) {
        for (const auto &[index, identifier, actor] : subTiles) {
            actor.messagePrecisely(MailboxDuplicationStrategy::replaceNewest, MailboxExecutionEnvironment::graphics,
                                   MFN(&Tiled2dMapVectorTile::refreshTerrainDisplacement));
        }
    }

    std::lock_guard<std::recursive_mutex> updateLock(updateMutex);
    for (const auto &[tileInfo, wrapper] : tileMaskMap) {
        applyTerrainDisplacementToMask(tileInfo, wrapper);
    }
    if (layerConfig && mapDescription) invalidateRenderPasses();
}

void Tiled2dMapVectorSourceTileDataManager::applyTerrainDisplacementToMask(const Tiled2dMapVersionedTileInfo &tileInfo,
                                                                           const Tiled2dMapLayerMaskWrapper &wrapper) {
    const auto maskObject = wrapper.getMaskObject();
    if (!maskObject) {
        return;
    }
    maskObject->setTerrainDisplacement(heightField &&
        heightField->terrainDisplacementFor(tileInfo.tileInfo.bounds, wrapper.getMeshSegments()).value_or(false), 0.0f);
}
