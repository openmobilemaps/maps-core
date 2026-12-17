/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorSourceRasterTileDataManager.h"
#include "Tiled2dMapElevationProvider.h"
#include "PolygonCompare.h"
#include "Tiled2dMapVectorLayer.h"
#include "Tiled2dMapVectorRasterTile.h"
#include "HashedTuple.h"
#include "TessellationSettings.h"
#include "Tiled2dMapVectorTile.h"

Tiled2dMapVectorSourceRasterTileDataManager::Tiled2dMapVectorSourceRasterTileDataManager(const WeakActor<Tiled2dMapVectorLayer> &vectorLayer,
                                                                                         const std::shared_ptr<VectorMapDescription> &mapDescription,
                                                                                         const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                                                                         const std::shared_ptr<VectorLayerDescription> &layerDescription,
                                                                                         const WeakActor<Tiled2dMapRasterSource> &rasterSource,
                                                                                         const Actor<Tiled2dMapVectorReadyManager> &readyManager,
                                                                                         const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager,
                                                                                         double dpFactor)
: Tiled2dMapVectorSourceTileDataManager(vectorLayer, mapDescription, layerConfig, layerDescription->source, readyManager, featureStateManager),
layerDescription(layerDescription), rasterSource(rasterSource), dpFactor(dpFactor) {}

void Tiled2dMapVectorSourceRasterTileDataManager::setElevationProvider(
    const std::shared_ptr<Tiled2dMapElevationProvider> &elevationProvider) {
    const bool terrainEdgesChanged = static_cast<bool>(this->elevationProvider) != static_cast<bool>(elevationProvider);
    Tiled2dMapVectorSourceDataManager::setElevationProvider(elevationProvider);
    if (terrainEdgesChanged) {
        rasterSource.message(MFN(&Tiled2dMapRasterSource::notifyTilesUpdates));
    }
}

int Tiled2dMapVectorSourceRasterTileDataManager::maskSubdivisionFactorFor(const Tiled2dMapTileInfo &tile) const {
    const auto map = mapInterface.lock();
    if (map && map->getGraphicsObjectFactory()->supportsHardwareTessellation() && elevationProvider) {
        // Preserve the footprint of the raster's existing overzoom patch grid.
        const auto overzoom = std::max(0, elevationProvider->getFinestZoomIdentifier() - tile.zoomIdentifier);
        return std::min(9, DISPLACED_RASTER_MASK_SUBDIVISION_FACTOR + overzoom);
    }
    return Tiled2dMapVectorSourceTileDataManager::maskSubdivisionFactorFor(tile);
}

void Tiled2dMapVectorSourceRasterTileDataManager::onTerrainDisplacementChanged() {
    if (terrainMasksNeedUpdate()) {
        rasterSource.message(MailboxDuplicationStrategy::replaceNewest, MFN(&Tiled2dMapRasterSource::notifyTilesUpdates));
    }
    Tiled2dMapVectorSourceTileDataManager::onTerrainDisplacementChanged();
}

void Tiled2dMapVectorSourceRasterTileDataManager::onRasterTilesUpdated(const std::string &layerName,
                                                                       VectorSet<Tiled2dMapRasterTileInfo> currentTileInfos) {
    if (updateFlag.test_and_set()) {
        return;
    }

    auto mapInterface = this->mapInterface.lock();
    if (mapInterface) mapInterface->invalidate();
    {
        auto graphicsFactory = mapInterface ? mapInterface->getGraphicsObjectFactory() : nullptr;
        auto coordinateConverterHelper = mapInterface ? mapInterface->getCoordinateConverterHelper() : nullptr;
        auto shaderFactory = mapInterface ? mapInterface->getShaderFactory() : nullptr;
        if (!graphicsFactory || !shaderFactory) {
            updateFlag.clear();
            return;
        }

        bool is3D = mapInterface->is3d();
        const bool usesTerrainEdges = is3D && elevationProvider != nullptr;

        std::vector<Tiled2dMapRasterTileInfo> tilesToAdd;
        std::unordered_set<Tiled2dMapVersionedTileInfo> tilesToRemove;
        std::unordered_map<Tiled2dMapVersionedTileInfo, TileState> tileStateUpdates;
        std::unordered_map<Tiled2dMapVersionedTileInfo, Tiled2dMapTileFadeInfo> tileFadeUpdates;
        std::unordered_map<Tiled2dMapVersionedTileInfo, Tiled2dMapLayerMaskWrapper> newTileMasks;

        {
            std::lock_guard<std::recursive_mutex> updateLock(updateMutex);
            updateFlag.clear();

            tilesToRemove.reserve(tiles.size());
            for (const auto &[tileInfo, _]: tiles) {
                tilesToRemove.insert(tileInfo);
            }

            for (const auto &rasterTileInfo: currentTileInfos) {
                tilesToRemove.erase(rasterTileInfo.tileInfo);
                tileFadeUpdates[rasterTileInfo.tileInfo] = rasterTileInfo.zoomLevelFadeInfo;
                if (tiles.count(rasterTileInfo.tileInfo) == 0) {
                    tilesToAdd.push_back(rasterTileInfo);
                } else {
                    if (rasterTileInfo.state == TileState::IN_SETUP) {
                        // Tile has been cleared in source, but is still available here
                        if (tilesReadyControlSet.find(rasterTileInfo.tileInfo) == tilesReadyControlSet.end()) {
                            // Tile is ready - propagate to source
                            readyManager.message(MFN(&Tiled2dMapVectorReadyManager::didProcessData), readyManagerIndex,
                                                 rasterTileInfo.tileInfo, 0);
                        }
                    }
                }
            }

            for (const auto &tileEntry: currentTileInfos) {
                tileStateUpdates[tileEntry.tileInfo] = tileEntry.state;

                const int maskFactor = is3D ? maskSubdivisionFactorFor(tileEntry.tileInfo.tileInfo)
                                            : POLYGON_MASK_SUBDIVISION_FACTOR;
                const int maskSegments = 1 << maskFactor;
                size_t existingPolygonHash = 0;
                int existingMaskSegments = 0;
                const auto pending = tileMasksToSetup.find(tileEntry.tileInfo);
                const auto installed = tileMaskMap.find(tileEntry.tileInfo);
                const auto existing = pending != tileMasksToSetup.end() ? &pending->second
                                    : installed != tileMaskMap.end() ? &installed->second : nullptr;
                if (existing) {
                    existingPolygonHash = existing->getPolygonHash();
                    existingMaskSegments = existing->getMeshSegments();
                }
                size_t hash = std::hash<std::vector<::PolygonCoord>>()(tileEntry.masks);
                std::hash_combine(hash, usesTerrainEdges);

                if (hash != existingPolygonHash || maskSegments != existingMaskSegments) {

                    const auto &tileMask = std::make_shared<PolygonMaskObject>(graphicsFactory,
                                                                               coordinateConverterHelper,
                                                                               is3D);
                    // Terrain skirts need a wider stencil footprint. On the bare globe, exact masks
                    // keep adjacent translucent tiles from shading the same pixels twice.
                    std::vector<::PolygonCoord> masks = tileEntry.masks;
                    if (usesTerrainEdges) {
                        const auto &b = tileEntry.tileInfo.tileInfo.bounds;
                        const double centerX = (b.topLeft.x + b.bottomRight.x) / 2.0;
                        const double centerY = (b.topLeft.y + b.bottomRight.y) / 2.0;
                        const double scale = 1.0 + RASTER_TILE_RENDER_OVERLAP_FACTOR;
                        for (auto &polygon : masks) {
                            for (auto &pos : polygon.positions) {
                                pos.x = centerX + (pos.x - centerX) * scale;
                                pos.y = centerY + (pos.y - centerY) * scale;
                            }
                            for (auto &hole : polygon.holes) {
                                for (auto &pos : hole) {
                                    pos.x = centerX + (pos.x - centerX) * scale;
                                    pos.y = centerY + (pos.y - centerY) * scale;
                                }
                            }
                        }
                    }
                    auto convertedTileBounds = mapInterface->getCoordinateConverterHelper()->convertRectToRenderSystem(tileEntry.tileInfo.tileInfo.bounds);
                    
                    double cx = (convertedTileBounds.bottomRight.x + convertedTileBounds.topLeft.x) / 2.0;
                    double cy = (convertedTileBounds.bottomRight.y + convertedTileBounds.topLeft.y) / 2.0;
                    double rx = is3D ? 1.0 * sin(cy) * cos(cx) : cx;
                    double ry = is3D ? 1.0 * cos(cy): cy;
                    double rz = is3D ? -1.0 * sin(cy) * sin(cx) : 0.0;

                    Vec3D origin(rx, ry, rz);
                    
                    std::optional<float> subdivision = std::nullopt;
                    if (is3D) {
                        if (graphicsFactory->supportsHardwareTessellation()) {
                            subdivision = float(maskFactor);
                        } else {
                            subdivision = std::min(
                                std::abs(convertedTileBounds.bottomRight.x - convertedTileBounds.topLeft.x) /
                                    maskSegments,
                                (M_PI * 2.0) / maskSegments);
                        }
                    }
                    tileMask->setPolygons(masks, origin, subdivision);
                    
                    newTileMasks[tileEntry.tileInfo] = Tiled2dMapLayerMaskWrapper(tileMask, hash, maskSegments);
                }
            }

            if (tilesToAdd.empty() && tilesToRemove.empty() && newTileMasks.empty() && tileStateUpdates.empty() && tileFadeUpdates.empty()) return;

            for (const auto &tile: tilesToAdd) {

                std::unordered_set<int32_t> indexControlSet;

                tiles[tile.tileInfo] = {};

                for (int32_t index = 0; index < mapDescription->layers.size(); index++) {
                    auto const &layer = mapDescription->layers.at(index);
                    if (layer->getType() != VectorLayerType::raster || layer->source != layerName) {
                        continue;
                    }

                    if (!(layer->minZoom <= tile.tileInfo.tileInfo.zoomIdentifier && layer->maxZoom >= tile.tileInfo.tileInfo.zoomIdentifier)) {
                        continue;
                    }

                    EvaluationContext evalContext = EvaluationContext(tile.tileInfo.tileInfo.zoomIdentifier, dpFactor,
                                                                      std::make_shared<FeatureContext>(), featureStateManager);
                    if (layerDescription->filter != nullptr && !layerDescription->filter->evaluateOr(evalContext, false)) {
                        continue;
                    }

                    const auto data = tile.textureHolder;
                    if (data) {

                        std::string identifier = layer->identifier;
                        Actor<Tiled2dMapVectorTile> actor = createTileActor(tile.tileInfo, layer);

                        if (actor) {
                            if (auto strongSelectionDelegate = selectionDelegate.lock()) {
                                actor.message(MFN(&Tiled2dMapVectorTile::setSelectionDelegate), strongSelectionDelegate);
                            }
                            actor.message(MFN(&Tiled2dMapVectorTile::setZoomLevelFade), tile.zoomLevelFadeInfo);

                            indexControlSet.insert(index);

                            tiles[tile.tileInfo].push_back({index, identifier, actor.strongActor<Tiled2dMapVectorTile>()});

                            actor.message(MFN(&Tiled2dMapVectorTile::setRasterTileData), data);
                        }
                    }
                }

                if (!indexControlSet.empty()) {
                    tilesReadyControlSet[tile.tileInfo] = indexControlSet;
                }

                readyManager.message(MFN(&Tiled2dMapVectorReadyManager::didProcessData), readyManagerIndex, tile.tileInfo, indexControlSet.empty() ? 0 : 1);
            }

            for (const auto &tileInfo : tilesToRemove) {
                rasterTileMasksToApply.erase(tileInfo);
            }

            // LOD masks can change while a tile stays selected. Apply them from update() on the
            // graphics thread before the frame is invalidated. Sending one actor message per tile
            // here races offscreen readiness and can capture a mixture of old and new masks.
            for (const auto &tile : currentTileInfos) {
                rasterTileMasksToApply[tile.tileInfo] = tile.masks;
            }

            for (const auto &[tileInfo, zoomLevelFadeInfo] : tileFadeUpdates) {
                auto subTilesIt = tiles.find(tileInfo);
                if (subTilesIt == tiles.end()) {
                    continue;
                }
                for (const auto &subTile : subTilesIt->second) {
                    std::get<2>(subTile).message(MFN(&Tiled2dMapVectorTile::setZoomLevelFade), zoomLevelFadeInfo);
                }
            }

            for (const auto &[tile, mask] : newTileMasks) {
                tileMasksToSetup.insert_or_assign(tile, mask);
            }
            this->tilesToRemove = std::unordered_set<Tiled2dMapVersionedTileInfo>(tilesToRemove);
            this->tileStateUpdates = std::unordered_map<Tiled2dMapVersionedTileInfo, TileState>(tileStateUpdates);
        }

        auto castedMe = std::static_pointer_cast<Tiled2dMapVectorSourceTileDataManager>(shared_from_this());
        auto selfActor = WeakActor<Tiled2dMapVectorSourceTileDataManager>(mailbox, castedMe);
        noPendingUpdateMasks.clear();
        selfActor.messagePrecisely(MailboxDuplicationStrategy::replaceNewest, MailboxExecutionEnvironment::graphics,
                                   MFN(&Tiled2dMapVectorSourceTileDataManager::update));
    }

}

bool Tiled2dMapVectorSourceRasterTileDataManager::update() {
    const bool requiresInvalidate = Tiled2dMapVectorSourceTileDataManager::update();

    std::lock_guard<std::recursive_mutex> updateLock(updateMutex);
    for (const auto &[tileInfo, masks] : rasterTileMasksToApply) {
        const auto subTiles = tiles.find(tileInfo);
        if (subTiles == tiles.end()) {
            continue;
        }
        for (const auto &[index, identifier, actor] : subTiles->second) {
            actor.unsafe()->setRasterTileMask(masks);
        }
    }
    rasterTileMasksToApply.clear();

    return requiresInvalidate;
}

LayerReadyState Tiled2dMapVectorSourceRasterTileDataManager::isReadyToRenderOffscreen() {
    const auto baseState = Tiled2dMapVectorSourceTileDataManager::isReadyToRenderOffscreen();
    if (baseState != LayerReadyState::READY) {
        return baseState;
    }

    // Raster tiles and elevation updates use their own actor mailboxes. Draining those mailboxes
    // here prevents the manager from reporting READY while a visible displaced tile still has no
    // DEM texture bound, which otherwise appears as a clear-colour rectangle in offscreen output.
    for (const auto &[tileInfo, state] : tileStateMap) {
        if (state != TileState::VISIBLE) {
            continue;
        }
        const auto tile = tiles.find(tileInfo);
        // Tiles without raster actors have no graphics setup to await.
        if (tile == tiles.end() || (!tile->second.empty() && tilesReady.count(tileInfo) == 0)) {
            return LayerReadyState::NOT_READY;
        }
        for (const auto &[index, identifier, actor] : tile->second) {
            const bool ready = actor.syncAccess([](const auto &tile) {
                const auto rasterTile = std::dynamic_pointer_cast<Tiled2dMapVectorRasterTile>(tile);
                return rasterTile && rasterTile->hasRequiredElevation();
            });
            if (!ready) {
                return LayerReadyState::NOT_READY;
            }
        }
    }

    // A tile can report a changed mesh while the loop above runs.
    return Tiled2dMapVectorSourceTileDataManager::isReadyToRenderOffscreen();
}

void Tiled2dMapVectorSourceRasterTileDataManager::onTileCompletelyReady(const Tiled2dMapVersionedTileInfo &tileInfo) {
    readyManager.message(MFN(&Tiled2dMapVectorReadyManager::setReady), readyManagerIndex, tileInfo, 1);
}

void Tiled2dMapVectorSourceRasterTileDataManager::updateLayerDescription(std::shared_ptr<VectorLayerDescription> layerDescription,
                                                                     int32_t legacyIndex, bool needsTileReplace) {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }

    VectorSet<Tiled2dMapRasterTileInfo> currentTileInfos;
    try {
        currentTileInfos = rasterSource.converse(MFN(&Tiled2dMapRasterSource::getCurrentTiles)).get();
    } catch (const std::exception &e) {
        LogError << "Exception while getting future result: " <<= e.what();
        return;
    }

    std::unordered_set<Tiled2dMapTileInfo> currentTilesStrippedInfos;
    for (const auto &tile : currentTileInfos) {
        currentTilesStrippedInfos.insert(tile.tileInfo.tileInfo);
    }

    for (const auto &tileData: currentTileInfos) {
        auto subTiles = tiles.find(tileData.tileInfo);
        if (subTiles == tiles.end()) {
            continue;
        }

        std::vector<Actor<Tiled2dMapVectorTile>> tilesToClear;

        EvaluationContext evalContext = EvaluationContext(subTiles->first.tileInfo.zoomIdentifier, dpFactor,
                                                          std::make_shared<FeatureContext>(), featureStateManager);
        if (currentTilesStrippedInfos.find(subTiles->first.tileInfo) == currentTilesStrippedInfos.end() ||
            (layerDescription->filter != nullptr && !layerDescription->filter->evaluateOr(evalContext, false))) {
            for (const auto &[position, id, tile] : subTiles->second) {
                tilesToClear.push_back(tile);
            }
            subTiles->second.clear();
        } else if (needsTileReplace) {
            // Remove invalid legacy tile (only one - identifier is unique)
            auto legacyPos = std::find_if(subTiles->second.begin(), subTiles->second.end(),
                                            [&identifier = layerDescription->identifier]
                                                    (const std::tuple<int32_t, std::string, Actor<Tiled2dMapVectorTile>> &subTile) {
                                                return std::get<1>(subTile) == identifier;
                                            });
            if (legacyPos != subTiles->second.end()) {
                tilesToClear.push_back(std::get<2>(*legacyPos));
                subTiles->second.erase(legacyPos);
            }

            // If new source of layer is not handled by this manager, continue
            if (layerDescription->source != source) {
                continue;
            }

            // Re-evaluate criteria for the tile creation of this specific sublayer
            if (!(layerDescription->minZoom <= tileData.tileInfo.tileInfo.zoomIdentifier && layerDescription->maxZoom >= tileData.tileInfo.tileInfo.zoomIdentifier)) {
                continue;
            }

            Actor<Tiled2dMapVectorTile> actor = createTileActor(tileData.tileInfo, layerDescription);
            if (actor) {
                if (auto strongSelectionDelegate = selectionDelegate.lock()) {
                    actor.message(MFN(&Tiled2dMapVectorTile::setSelectionDelegate), strongSelectionDelegate);
                }

                if (subTiles->second.empty()) {
                    subTiles->second.push_back(
                            {legacyIndex, layerDescription->identifier, actor.strongActor<Tiled2dMapVectorTile>()});
                } else {
                    auto insertionPoint = std::lower_bound(subTiles->second.begin(), subTiles->second.end(), legacyIndex, [](const auto& subTile, int index) {
                        return std::get<0>(subTile) < index;
                    });

                    subTiles->second.insert(insertionPoint, {legacyIndex, layerDescription->identifier, actor.strongActor<Tiled2dMapVectorTile>()});
                }

                auto indexControlSet = tilesReadyControlSet.find(tileData.tileInfo);
                if (indexControlSet == tilesReadyControlSet.end()) {
                    tilesReadyControlSet[tileData.tileInfo] = {legacyIndex};
                } else {
                    indexControlSet->second.insert(legacyIndex);
                }
                tilesReady.erase(tileData.tileInfo);

                actor.message(MFN(&Tiled2dMapVectorTile::setZoomLevelFade), tileData.zoomLevelFadeInfo);
                actor.message(MFN(&Tiled2dMapVectorTile::setRasterTileData), tileData.textureHolder);
            }
        } else {
            for (auto &[index, identifier, tile]  : subTiles->second) {

                auto indexControlSet = tilesReadyControlSet.find(tileData.tileInfo);
                if (indexControlSet == tilesReadyControlSet.end()) {
                    tilesReadyControlSet[tileData.tileInfo] = {legacyIndex};
                } else {
                    indexControlSet->second.insert(legacyIndex);
                }
                tilesReady.erase(tileData.tileInfo);

                if (identifier == layerDescription->identifier) {
                    tile.message(MFN(&Tiled2dMapVectorTile::setZoomLevelFade), tileData.zoomLevelFadeInfo);
                    tile.message(MFN(&Tiled2dMapVectorTile::updateRasterLayerDescription), layerDescription, tileData.textureHolder);
                    break;
                }
            }
        }

        if (!tilesToClear.empty()) {
            auto castedMe = std::static_pointer_cast<Tiled2dMapVectorSourceRasterTileDataManager>(shared_from_this());
            auto selfActor = WeakActor<Tiled2dMapVectorSourceRasterTileDataManager>(mailbox, castedMe);
            selfActor.message(MailboxExecutionEnvironment::graphics, MFN(&Tiled2dMapVectorSourceRasterTileDataManager::clearTiles), tilesToClear);
        }
    }
}

void Tiled2dMapVectorSourceRasterTileDataManager::reloadLayerContent(
        const std::vector<std::tuple<std::shared_ptr<VectorLayerDescription>, int32_t>> &descriptionLayerIndexPairs) {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }

    VectorSet<Tiled2dMapRasterTileInfo> currentTileInfos;
    try {
        currentTileInfos = rasterSource.converse(MFN(&Tiled2dMapRasterSource::getCurrentTiles)).get();
    } catch (const std::exception &e) {
        LogError << "Exception while getting future result: " <<= e.what();
        return;
    }

    std::unordered_set<Tiled2dMapTileInfo> currentTilesStrippedInfos;
    for (const auto &tile : currentTileInfos) {
        currentTilesStrippedInfos.insert(tile.tileInfo.tileInfo);
    }

    for (const auto &[layerDescription, layerIndex]: descriptionLayerIndexPairs) {
        for (const auto &tileData: currentTileInfos) {
            auto subTiles = tiles.find(tileData.tileInfo);
            if (subTiles == tiles.end()) {
                continue;
            }

            std::vector<Actor<Tiled2dMapVectorTile>> tilesToClear;

            EvaluationContext evalContext = EvaluationContext(subTiles->first.tileInfo.zoomIdentifier, dpFactor,
                                                              std::make_shared<FeatureContext>(), featureStateManager);
            if (currentTilesStrippedInfos.find(subTiles->first.tileInfo) == currentTilesStrippedInfos.end() ||
                (layerDescription->filter != nullptr && !layerDescription->filter->evaluateOr(evalContext, false))) {
                for (const auto &[position, id, tile] : subTiles->second) {
                    tilesToClear.push_back(tile);
                }
                subTiles->second.clear();
            } else {
                // Remove invalid legacy tile (only one - identifier is unique)
                auto legacyPos = std::find_if(subTiles->second.begin(), subTiles->second.end(),
                                              [&identifier = layerDescription->identifier]
                                                      (const std::tuple<int32_t, std::string, Actor<Tiled2dMapVectorTile>> &subTile) {
                                                  return std::get<1>(subTile) == identifier;
                                              });
                if (legacyPos != subTiles->second.end()) {
                    tilesToClear.push_back(std::get<2>(*legacyPos));
                    subTiles->second.erase(legacyPos);
                }

                Actor<Tiled2dMapVectorTile> actor = createTileActor(tileData.tileInfo, layerDescription);
                if (actor) {
                    if (auto strongSelectionDelegate = selectionDelegate.lock()) {
                        actor.message(MFN(&Tiled2dMapVectorTile::setSelectionDelegate), strongSelectionDelegate);
                    }

                    if (subTiles->second.empty()) {
                        subTiles->second.push_back(
                                {layerIndex, layerDescription->identifier, actor.strongActor<Tiled2dMapVectorTile>()});
                    } else {
                        auto insertionPoint = std::lower_bound(subTiles->second.begin(), subTiles->second.end(), layerIndex,
                                                               [](const auto &subTile, int index) {
                                                                   return std::get<0>(subTile) < index;
                                                               });

                        subTiles->second.insert(insertionPoint,
                                                {layerIndex, layerDescription->identifier,
                                                 actor.strongActor<Tiled2dMapVectorTile>()});
                    }

                    auto indexControlSet = tilesReadyControlSet.find(tileData.tileInfo);
                    if (indexControlSet == tilesReadyControlSet.end()) {
                        tilesReadyControlSet[tileData.tileInfo] = {layerIndex};
                    } else {
                        indexControlSet->second.insert(layerIndex);
                    }
                    tilesReady.erase(tileData.tileInfo);

                    actor.message(MFN(&Tiled2dMapVectorTile::setZoomLevelFade), tileData.zoomLevelFadeInfo);
                    actor.message(MFN(&Tiled2dMapVectorTile::setRasterTileData), tileData.textureHolder);
                }
            }

            if (!tilesToClear.empty()) {
                auto castedMe = std::static_pointer_cast<Tiled2dMapVectorSourceRasterTileDataManager>(shared_from_this());
                auto selfActor = WeakActor<Tiled2dMapVectorSourceRasterTileDataManager>(mailbox, castedMe);
                selfActor.message(MailboxExecutionEnvironment::graphics,
                                  MFN(&Tiled2dMapVectorSourceRasterTileDataManager::clearTiles),
                                  tilesToClear);
            }
        }
    }
}


void Tiled2dMapVectorSourceRasterTileDataManager::clearTiles(const std::vector<Actor<Tiled2dMapVectorTile>> &tilesToClear) {
    for (const auto &tile: tilesToClear) {
        tile.syncAccess([&](auto tileActor){
            tileActor->clear();
        });
    }
}
