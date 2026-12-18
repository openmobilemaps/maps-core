/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include <stdexcept>
#include "Tiled2dMapRasterLayer.h"
#include "LambdaTask.h"
#include "LoaderHelper.h"
#include "MapCameraInterface.h"
#include "MapConfig.h"
#include "MapTerrain.h"
#include "PolygonCompare.h"
#include "RenderConfigInterface.h"
#include "RenderObject.h"
#include "RenderPass.h"
#include "ShaderFactoryInterface.h"
#include <Logger.h>
#include <chrono>
#include <map>
#include "TessellationSettings.h"
#include "HashedTuple.h"
#include "TileSphereSubdivision.h"

struct TileInfoHasherIgnoringT {
    std::size_t operator()(const Tiled2dMapTileInfo& info) const {
        return std::hash<decltype(info.keyTupleWithoutT())>()(info.keyTupleWithoutT());
    }
};

struct TileInfoEqualIgnoringT {
    bool operator()(const Tiled2dMapTileInfo& a, const Tiled2dMapTileInfo& b) const {
        return a.keyTupleWithoutT() == b.keyTupleWithoutT();
    }
};

using TileGroupBestTMap = std::unordered_map<Tiled2dMapTileInfo, int, TileInfoHasherIgnoringT, TileInfoEqualIgnoringT>;

Tiled2dMapRasterLayer::Tiled2dMapRasterLayer(const std::shared_ptr<::Tiled2dMapLayerConfig> &layerConfig,
                                             const std::vector<std::shared_ptr<::LoaderInterface>> &tileLoaders,
                                             bool registerToTouchHandler,
                                             bool visualizeSampling)
    : Tiled2dMapLayer()
    , layerConfig(layerConfig)
    , tileLoaders(tileLoaders)
    , visualizeSampling(visualizeSampling)
    , registerToTouchHandler(registerToTouchHandler) {
    if (!layerConfig) throw std::invalid_argument("Raster layers require a tile config");
}

Tiled2dMapRasterLayer::Tiled2dMapRasterLayer(const std::shared_ptr<::Tiled2dMapLayerConfig> &layerConfig,
                                             const std::vector<std::shared_ptr<::LoaderInterface>> &tileLoaders,
                                             const std::shared_ptr<::MaskingObjectInterface> &mask, bool registerToTouchHandler)
    : Tiled2dMapLayer()
    , layerConfig(layerConfig)
    , tileLoaders(tileLoaders)
    , mask(mask)
    , visualizeSampling(false)
    , registerToTouchHandler(registerToTouchHandler) {}

Tiled2dMapRasterLayer::Tiled2dMapRasterLayer(const std::shared_ptr<::Tiled2dMapLayerConfig> &layerConfig,
                                             const std::vector<std::shared_ptr<::LoaderInterface>> &tileLoaders,
                                             const std::shared_ptr<::ShaderProgramInterface> &shader, bool registerToTouchHandler)
    : Tiled2dMapLayer()
    , layerConfig(layerConfig)
    , tileLoaders(tileLoaders)
    , shader(shader)
    , visualizeSampling(false)
    , registerToTouchHandler(registerToTouchHandler) {}

void Tiled2dMapRasterLayer::onAdded(const std::shared_ptr<::MapInterface> &mapInterface, int32_t layerIndex) {
    std::shared_ptr<Mailbox> selfMailbox = mailbox;
    if (!mailbox) {
        selfMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
    }

    if (!usesTerrainTileGeometry() && sourceInterfaces.empty()) {
        auto castedMe = std::static_pointer_cast<Tiled2dMapRasterLayer>(shared_from_this());
        auto selfActor = WeakActor<Tiled2dMapRasterSourceListener>(selfMailbox, castedMe);

        auto mailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
        rasterSource.emplaceObject(mailbox, mapInterface->getMapConfig(), layerConfig, mapInterface->getCoordinateConverterHelper(),
                                   mapInterface->getScheduler(), tileLoaders, selfActor,
                                   mapInterface->getCamera()->getScreenDensityPpi(), layerConfig->getLayerName());
        setSourceMaskTileGeometryTileSelectionOptimization(usesMaskTileGeometry());

        setSourceInterfaces({rasterSource.weakActor<Tiled2dMapSourceInterface>()});
        {
            // Availability can arrive on a loader thread while the source is being attached.
            std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
            applyTileAvailability(tileAvailability);
        }
    }

    mailbox = selfMailbox;
    Tiled2dMapLayer::onAdded(mapInterface, layerIndex);

    {
        terrainConsumer = terrainForMap(mapInterface);
        if (terrainConsumer) {
            const std::weak_ptr<Tiled2dMapRasterLayer> weakSelf =
                std::static_pointer_cast<Tiled2dMapRasterLayer>(shared_from_this());
            terrainConsumer->addConsumer(this, [weakSelf] {
                if (const auto self = weakSelf.lock()) {
                    self->onMapTerrainChanged();
                }
            }, usesTerrainTileGeometry() ? MapTerrain::TilesCallback([weakSelf](const auto &tiles) {
                if (const auto self = weakSelf.lock()) {
                    self->onTilesUpdated(self->layerConfig->getLayerName(), tiles.copy());
                }
            }) : MapTerrain::TilesCallback{});
        }
    }

    if (registerToTouchHandler) {
        mapInterface->getTouchHandler()->insertListener(std::dynamic_pointer_cast<TouchInterface>(shared_from_this()), layerIndex);
    }
}

void Tiled2dMapRasterLayer::onRemoved() {
    if (terrainConsumer) {
        terrainConsumer->removeConsumer(this);
        std::lock_guard<std::recursive_mutex> lock(updateMutex);
        terrainConsumer.reset();
        sharedHeightField.reset();
    }
    auto mapInterface = this->mapInterface;
    if (mapInterface && registerToTouchHandler) {
        mapInterface->getTouchHandler()->removeListener(std::dynamic_pointer_cast<TouchInterface>(shared_from_this()));
    }

    {
        std::lock_guard<std::recursive_mutex> lock(updateMutex);
        for (const auto &[_, tileObject] : tileObjectMap) {
            tileObject->getGraphicsObject()->clear();
        }
        for (const auto &[_, tileMask] : tileMaskMap) {
            tileMask.getGraphicsObject()->clear();
        }
        pendingTileGraphics.clear();
        tileStateUpdates.clear();
        appliedTileSubdivisionFactors.clear();
    }

    Tiled2dMapLayer::onRemoved();
}

std::shared_ptr<::LayerInterface> Tiled2dMapRasterLayer::asLayerInterface() { return shared_from_this(); }

void Tiled2dMapRasterLayer::update() {
    if (isHidden) {
        return;
    }
    auto mapInterface = this->mapInterface;
    if (mapInterface && rendering) rendering->update(mapInterface);
    if (mapInterface && mask) {
        if (!mask->asGraphicsObject()->isReady())
            mask->asGraphicsObject()->setup(mapInterface->getRenderingContext());
    }
    std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);
    for (auto const &tile : tileObjectMap) {
        if (tile.second)
            tile.second->update();
    }
}

std::vector<std::shared_ptr<::RenderPassInterface>> Tiled2dMapRasterLayer::buildRenderPasses() {
    if (isHidden) {
        return {};
    }
    std::lock_guard<std::recursive_mutex> overlayLock(renderPassMutex);
    return renderPasses;
}

void Tiled2dMapRasterLayer::pause() {
    Tiled2dMapLayer::pause();
    if (mask) {
        if (mask->asGraphicsObject()->isReady())
            mask->asGraphicsObject()->pause();
    }
    std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);
    for (const auto &tileObject : tileObjectMap) {
        if (tileObject.second && tileObject.second->getGraphicsObject()->isReady()) {
            tileObject.second->getGraphicsObject()->pause();
        }
    }
    for (const auto &tileMask : tileMaskMap) {
        if (tileMask.second.getGraphicsObject() && tileMask.second.getGraphicsObject()->isReady())
            tileMask.second.getGraphicsObject()->pause();
    }
}

void Tiled2dMapRasterLayer::resume() {
    Tiled2dMapLayer::resume();
    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }

    if (mask) {
        if (!mask->asGraphicsObject()->isReady())
            mask->asGraphicsObject()->resume(renderingContext);
    }
    std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);
    for (const auto &[tileInfo, tileObject] : tileObjectMap) {
        if (tileObject && !tileObject->getGraphicsObject()->isReady()) {
            tileObject->getGraphicsObject()->setup(renderingContext);
            if (tileInfo.textureHolder) {
                loadTileTextures(tileObject, renderingContext, tileInfo);
            }
        }
    }
    for (const auto &tileMask : tileMaskMap) {
        if (tileMask.second.getGraphicsObject()) {
            tileMask.second.getGraphicsObject()->resume(renderingContext);
        }
    }

    for (const auto &source : sourceInterfaces) {
        source.message(MFN(&Tiled2dMapSourceInterface::notifyTilesUpdates));
    }
}

void Tiled2dMapRasterLayer::setT(int32_t t) {
    Tiled2dMapLayer::setT(t);
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    for (const auto &sourceInterface : sourceInterfaces) {
        sourceInterface.message(MFN(&Tiled2dMapSourceInterface::notifyTilesUpdates));
    }
    generateRenderPasses();
    if(mapInterface) {
        mapInterface->invalidate();
    }
}

bool Tiled2dMapRasterLayer::shouldLoadTile(const Tiled2dMapTileInfo &tileInfo) {
    return abs(tileInfo.t - curT) <= layerConfig->getZoomInfo().numDrawPreviousOrLaterTLayers;
}

bool Tiled2dMapRasterLayer::shouldKeepTile(const Tiled2dMapTileInfo& tileInfo){
    return true;
}

void Tiled2dMapRasterLayer::onTilesUpdated(const std::string &layerName, VectorSet<Tiled2dMapRasterTileInfo> currentTileInfos) {
    auto lockSelfPtr = std::static_pointer_cast<Tiled2dMapRasterLayer>(shared_from_this());
    auto mapInterface = lockSelfPtr ? lockSelfPtr->mapInterface : nullptr;
    // Request completion can change readiness without changing tile graphics.
    if (mapInterface) mapInterface->invalidate();
    auto graphicsFactory = mapInterface ? mapInterface->getGraphicsObjectFactory() : nullptr;
    auto coordinateConverterHelper = mapInterface ? mapInterface->getCoordinateConverterHelper() : nullptr;
    auto shaderFactory = mapInterface ? mapInterface->getShaderFactory() : nullptr;
    auto scheduler = mapInterface ? mapInterface->getScheduler() : nullptr;
    if (!graphicsFactory || !shaderFactory || !scheduler) {
        return;
    }

    bool is3D = mapInterface->is3d();

    {
        std::vector<std::pair<Tiled2dMapRasterTileInfo, std::shared_ptr<Textured2dLayerObject>>> tilesToSetup, tilesToClean;
        std::vector<std::shared_ptr<MaskingObjectInterface>> newMaskObjects;
        std::vector<std::shared_ptr<MaskingObjectInterface>> obsoleteMaskObjects;
        bool tileGeometryUpdates = false;
        bool tileGraphicsUpdates = false;
        std::vector<Tiled2dMapRasterTileInfo> sortedTileInfos(currentTileInfos.begin(), currentTileInfos.end());

        // Sort the vector by the absolute difference from curT
        auto t = curT;
        std::sort(sortedTileInfos.begin(),
                  sortedTileInfos.end(),
                  [t](const Tiled2dMapRasterTileInfo &a,
                      const Tiled2dMapRasterTileInfo &b) {
                      return std::abs(a.tileInfo.tileInfo.t - t) < std::abs(b.tileInfo.tileInfo.t - t);
                  });
        // Terrain callbacks can replace the pipeline while source updates arrive on a worker.
        std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);
        const bool useGeometryMask = usesMaskTileGeometry();
        const bool useStencilMask = usesStencilTileMasking();
        std::vector<Tiled2dMapRasterTileInfo> tileStateUpdates;

        {
            std::unordered_set<Tiled2dMapRasterTileInfo> tilesToAdd;
            for (const auto &rasterTileInfo : sortedTileInfos) {
                if (shouldLoadTile(rasterTileInfo.tileInfo.tileInfo)) {
                    auto it = tileObjectMap.find(rasterTileInfo);
                    if (it == tileObjectMap.end()) {
                        auto found =
                            std::find_if(this->tilesToSetup.begin(), this->tilesToSetup.end(),
                                         [&rasterTileInfo](const auto &tilePair) { return tilePair.first == rasterTileInfo; });

                        if (found == this->tilesToSetup.end()) {
                            tilesToAdd.insert(rasterTileInfo);
                        } else if (is3D) {
                            // This object has not entered a render pass yet.
                            found->second->setSubdivisionFactor(tileSubdivisionFactor(rasterTileInfo));
                        }
                    } else if (is3D) {
                        const auto factor = tileSubdivisionFactor(rasterTileInfo);
                        const auto pendingIt = pendingTileGraphics.find(rasterTileInfo.tileInfo);
                        const auto appliedIt = appliedTileSubdivisionFactors.find(rasterTileInfo.tileInfo);
                        const auto currentFactor = pendingIt != pendingTileGraphics.end() && pendingIt->second.subdivision
                            ? pendingIt->second.subdivision : appliedIt == appliedTileSubdivisionFactors.end()
                                ? std::optional<int32_t>{} : std::optional<int32_t>{appliedIt->second};
                        if (currentFactor != factor) {
                            auto &pending = pendingTileGraphics[rasterTileInfo.tileInfo];
                            pending.object = it->second;
                            pending.subdivision = factor;
                            tilesToSetup.emplace_back(rasterTileInfo, it->second);
                            tileGraphicsUpdates = true;
                        }
                    }
                }
            }

            std::unordered_map<Tiled2dMapVersionedTileInfo, Tiled2dMapLayerMaskWrapper> newTileMasks;

            std::unordered_set<Tiled2dMapRasterTileInfo> tilesToRemove;
            // A tile can disappear and return before its queued graphics cleanup runs.
            this->tilesToClean.erase(
                std::remove_if(this->tilesToClean.begin(), this->tilesToClean.end(),
                               [&currentTileInfos](const auto &entry) {
                                   return currentTileInfos.find(entry.first) != currentTileInfos.end();
                               }),
                this->tilesToClean.end());
            for (const auto &tileEntry : tileObjectMap) {
                auto currentTileInfosIt = currentTileInfos.find(tileEntry.first);
                if (currentTileInfosIt == currentTileInfos.end() || !shouldKeepTile(tileEntry.first.tileInfo.tileInfo)) {
                    tilesToRemove.insert(tileEntry.first);
                } else {
                    if (tileEntry.first.state != currentTileInfosIt->state ||
                        this->tileStateUpdates.count(tileEntry.first.tileInfo) != 0) {
                        tileStateUpdates.push_back(*currentTileInfosIt);
                    }
                }
            }

            if (useStencilMask) {
                for (const auto &tileEntry : tileObjectMap) {
                    if (tilesToRemove.count(tileEntry.first) == 0) {
                        const auto &curTile = currentTileInfos.find(tileEntry.first);
                        const auto maskSubdivision = is3D && graphicsFactory->supportsHardwareTessellation()
                                                         ? std::optional<float>(maskSubdivisionFactor(*curTile))
                                                         : std::nullopt;
                        size_t hash = std::hash<std::vector<::PolygonCoord>>()(curTile->masks);
                        std::hash_combine(hash, maskSubdivision.value_or(-1.0f));

                        if (tileMaskMap[tileEntry.first.tileInfo].getPolygonHash() != hash) {
                            const auto &tileMask =
                                std::make_shared<PolygonMaskObject>(graphicsFactory, coordinateConverterHelper, is3D);

                            tileMask->setPolygons(curTile->masks, Vec3D(0, 0, 0), maskSubdivision); // PRECISION-ISSUE TODO
                            applySharedTerrainToMask(tileMask, curTile->tileInfo.tileInfo.bounds);
                            newTileMasks[tileEntry.first.tileInfo] = Tiled2dMapLayerMaskWrapper(tileMask, hash);
                        }
                    }
                }
            }

            if (useGeometryMask) {
                for (const auto &tileEntry : tileObjectMap) {
                    if (tilesToRemove.count(tileEntry.first) != 0) {
                        continue;
                    }

                    const auto curTile = currentTileInfos.find(tileEntry.first);
                    if (curTile == currentTileInfos.end()) {
                        continue;
                    }

                    const size_t hash = std::hash<std::vector<::PolygonCoord>>()(curTile->masks);
                    const auto hashIt = tileGeometryMaskHashes.find(tileEntry.first.tileInfo);
                    if (hashIt == tileGeometryMaskHashes.end() || hashIt->second != hash) {
                        auto &pending = pendingTileGraphics[curTile->tileInfo];
                        pending.object = tileEntry.second;
                        pending.polygon = tileEntry.second->preparePolygonGeometry(
                            curTile->masks, curTile->tileInfo.tileInfo.bounds,
                            tileRenderOverlap(is3D, true), usesTerrainEdgeGeometry());
                        tileGeometryMaskHashes[curTile->tileInfo] = hash;
                        tileGeometryUpdates = true;
                        tilesToSetup.emplace_back(tileEntry.first, tileEntry.second);
                    }
                }
            }

            if (tilesToAdd.empty() && tilesToRemove.empty() && newTileMasks.empty() && tileStateUpdates.empty() &&
                !tileGeometryUpdates && !tileGraphicsUpdates) {
                return;
            }

            auto const &zoomInfo = layerConfig->getZoomInfo();
            for (const auto &tile : tilesToAdd) {
                bool found = false;
                for (const auto &[exTile, object] : this->tilesToSetup) {
                    if (exTile == tile) {
                        found = true;
                        break;
                    }
                }
                if (found) {
                    continue;
                }
                std::shared_ptr<Textured2dLayerObject> tileObject;
                if (shader) {
                    if (useGeometryMask) {
                        auto texturedPolygon = graphicsFactory->createTexturedPolygon(shader);
                        tileObject = std::make_shared<Textured2dLayerObject>(texturedPolygon, mapInterface, is3D);
                    } else {
                        auto quad = graphicsFactory->createQuad(shader);
                        tileObject = std::make_shared<Textured2dLayerObject>(quad, mapInterface, is3D);
                    }
                    tileObject->setMinMagFilter(textureFilterType);
                } else {
                    // Quad UVs already account for overlap; polygon UVs still need shader compensation.
                    const float textureOverlap = useGeometryMask ? tileRenderOverlap(is3D, true) : 0.0f;
                    auto rasterShader = rendering
                        ? createRenderingShaderForTile(tile.tileInfo.tileInfo.bounds, is3D,
                                                       graphicsFactory->supportsHardwareTessellation(), useGeometryMask, textureOverlap)
                        : createRasterShaderForTileWithBounds(tile.tileInfo.tileInfo.bounds, shaderFactory, graphicsFactory, is3D, useGeometryMask);
                    rasterShader->asShaderProgramInterface()->setBlendMode(rendering ? rendering->getBlendMode() : blendMode);
                    if (useGeometryMask) {
                        auto texturedPolygon = graphicsFactory->createTexturedPolygon(rasterShader->asShaderProgramInterface());
                        tileObject = std::make_shared<Textured2dLayerObject>(
                            texturedPolygon, rasterShader, mapInterface, is3D);
                    } else {
                        auto quad = createQuadForTile(graphicsFactory, rasterShader, is3D);
                        tileObject = std::make_shared<Textured2dLayerObject>(
                            quad, rasterShader, mapInterface, is3D);
                    }
                    tileObject->setMinMagFilter(textureFilterType);
                    if (zoomInfo.numDrawPreviousLayers == 0 || !animationsEnabled || zoomInfo.maskTile || is3D) {
                        tileObject->setStyle(style);
                    } else {
                        auto startStyle = style;
                        startStyle.opacity = 0.0;

                        tileObject->beginStyleAnimation(startStyle, style, 150);
                    }
                }
                if (is3D) {
                    const auto factor = tileSubdivisionFactor(tile);
                    tileObject->setSubdivisionFactor(factor);
                    appliedTileSubdivisionFactors[tile.tileInfo] = factor;
                }
                if (useGeometryMask) {
                    const size_t hash = std::hash<std::vector<::PolygonCoord>>()(tile.masks);
                    tileObject->setPolygons(tile.masks, tile.tileInfo.tileInfo.bounds,
                                            tileRenderOverlap(is3D, true), usesTerrainEdgeGeometry());
                    tileGeometryMaskHashes[tile.tileInfo] = hash;
                } else {
                    tileObject->setRectCoord(tile.tileInfo.tileInfo.bounds,
                                             is3D ? RASTER_TILE_RENDER_OVERLAP_FACTOR : 0.0);
                }
                applySharedTerrainToTile(tileObject, tile.tileInfo.tileInfo.bounds);
                tilesToSetup.emplace_back(std::make_pair(tile, tileObject));

                tileObjectMap[tile] = tileObject;

                if (newTileMasks.count(tile.tileInfo) == 0 && useStencilMask) {
                    const auto &tileMask = std::make_shared<PolygonMaskObject>(graphicsFactory, coordinateConverterHelper, is3D);
                    const size_t hash = std::hash<std::vector<::PolygonCoord>>()(tile.masks);
                    const auto maskSubdivision = is3D && graphicsFactory->supportsHardwareTessellation()
                                                     ? std::optional<float>(maskSubdivisionFactor(tile))
                                                     : std::nullopt;
                    tileMask->setPolygons(tile.masks, Vec3D(0, 0, 0), maskSubdivision); // PRECISION-ISSUE TODO
                    applySharedTerrainToMask(tileMask, tile.tileInfo.tileInfo.bounds);
                    newTileMasks[tile.tileInfo] = Tiled2dMapLayerMaskWrapper(tileMask, hash);
                }
            }

            for (const auto &newMaskEntry : newTileMasks) {
                const auto &entryIt = tileMaskMap.find(newMaskEntry.first);

                if (entryIt != tileMaskMap.end()) {
                    obsoleteMaskObjects.emplace_back(entryIt->second.getGraphicsMaskObject());
                    entryIt->second = newMaskEntry.second;
                }

                tileMaskMap[newMaskEntry.first] = newMaskEntry.second;
                newMaskObjects.emplace_back(newMaskEntry.second.getGraphicsMaskObject());
            }

            for (const auto &tile : tilesToRemove) {
                bool found = std::any_of(this->tilesToClean.begin(), this->tilesToClean.end(),
                                         [&tile](const auto &tilePair) { return tilePair.first == tile; });
                if (!found) {
                    auto tileObject = tileObjectMap.at(tile);
                    tilesToClean.emplace_back(std::make_pair(tile, tileObject));
                    tileGeometryMaskHashes.erase(tile.tileInfo);
                    pendingTileGraphics.erase(tile.tileInfo);
                    this->tileStateUpdates.erase(tile.tileInfo);
                    appliedTileSubdivisionFactors.erase(tile.tileInfo);
                }
            }
        }

        if (!(tilesToSetup.empty() && tilesToClean.empty() && newMaskObjects.empty() && obsoleteMaskObjects.empty() &&
              tileStateUpdates.empty() && !tileGeometryUpdates && !tileGraphicsUpdates)) {
            auto castedMe = std::static_pointer_cast<Tiled2dMapRasterLayer>(shared_from_this());
            auto selfActor = WeakActor<Tiled2dMapRasterLayer>(mailbox, castedMe);
            this->tilesToSetup.insert(this->tilesToSetup.end(), tilesToSetup.begin(), tilesToSetup.end());
            this->tilesToClean.insert(this->tilesToClean.end(), tilesToClean.begin(), tilesToClean.end());
            this->newMaskObjects.insert(this->newMaskObjects.end(), newMaskObjects.begin(), newMaskObjects.end());
            this->obsoleteMaskObjects.insert(this->obsoleteMaskObjects.end(), obsoleteMaskObjects.begin(),
                                             obsoleteMaskObjects.end());
            for (const auto &stateUpdate : tileStateUpdates) {
                this->tileStateUpdates.insert_or_assign(stateUpdate.tileInfo, stateUpdate);
            }
            selfActor.messagePrecisely(MailboxDuplicationStrategy::replaceNewest, MailboxExecutionEnvironment::graphics,
                                       MFN(&Tiled2dMapRasterLayer::setupTiles));
        }
    }
}

void Tiled2dMapRasterLayer::setupTiles() {
    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }

    std::vector<Tiled2dMapVersionedTileInfo> tilesReady;
    {
        std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);

        for (const auto &mask : newMaskObjects) {
            const auto &object = mask->asGraphicsObject();
            if (!object->isReady())
                object->setup(mapInterface->getRenderingContext());
        }
        newMaskObjects.clear();

        for (const auto &mask : obsoleteMaskObjects) {
            mask->asGraphicsObject()->clear();
        }
        obsoleteMaskObjects.clear();

        for (const auto &[tile, tileObject] : tilesToClean) {
            tileObject->getGraphicsObject()->clear();
            tileObjectMap.erase(tile);
            tileMaskMap.erase(tile.tileInfo);
            tileGeometryMaskHashes.erase(tile.tileInfo);
        }

        for (const auto &[tileId, stateUpdate] : tileStateUpdates) {
            auto extracted = tileObjectMap.extract(stateUpdate);
            if (extracted) {
                extracted.key() = stateUpdate;
                tileObjectMap.insert(std::move(extracted));
            }
        }
        tileStateUpdates.clear();
        applyPendingTileGraphics();

        for (const auto &tile : tilesToSetup) {
            const auto &tileInfo = tile.first;
            const auto &tileObject = tile.second;
            const auto current = tileObjectMap.find(tileInfo);
            if (!tileObject || current == tileObjectMap.end() || current->second != tileObject ||
                tileObject->getGraphicsObject()->isReady()) {
                continue;
            }

            tileObject->getGraphicsObject()->setup(renderingContext);

            if (tileInfo.textureHolder) {
                loadTileTextures(tileObject, renderingContext, tileInfo);
            }
            // the texture holder can be empty, some tileserver serve 0 byte textures
            tilesReady.push_back(tileInfo.tileInfo);
        }
        tilesToSetup.clear();
    }

    generateRenderPasses();

    // remove the texture after setting the new renderpasses
    // otherwise it could happen, that in the meantime a already existing object gets rendered
    {
        std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);
        for (const auto &[tile, tileObject] : tilesToClean) {
            if (!tileObject)
                continue;
            tileObject->removeTexture();
        }
        tilesToClean.clear();
    }

    if (!usesTerrainTileGeometry()) {
        rasterSource.message(MFN(&Tiled2dMapRasterSource::setTilesReady), tilesReady);
    }

    updateReadyStateListenerIfNeeded();

    mapInterface->invalidate();
}

void Tiled2dMapRasterLayer::applyPendingTileGraphics() {
    for (const auto &[tileId, pending] : pendingTileGraphics) {
        const auto key = Tiled2dMapRasterTileInfo(tileId, nullptr, {}, TileState::VISIBLE, 0);
        const auto current = tileObjectMap.find(key);
        if (current == tileObjectMap.end() || current->second != pending.object) {
            continue;
        }
        if (pending.subdivision) {
            pending.object->setSubdivisionFactor(*pending.subdivision);
            appliedTileSubdivisionFactors[tileId] = *pending.subdivision;
        }
        if (pending.polygon) {
            pending.object->applyPolygonGeometry(*pending.polygon);
        }
    }
    pendingTileGraphics.clear();
}

void Tiled2dMapRasterLayer::generateRenderPasses() {

    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext)
        return;
    const bool is3D = mapInterface->is3d();

    std::vector<std::shared_ptr<RenderPassInterface>> newRenderPasses;
    std::vector<std::pair<Tiled2dMapRasterTileInfo, std::shared_ptr<::RenderObjectInterface>>> rasterEntries;
    std::vector<RasterRenderPassEntry> renderPassEntries;

    {
        std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);

        TileGroupBestTMap bestT;

        for (const auto& entry : tileObjectMap) {
            if (entry.first.state != TileState::VISIBLE) {
                continue;
            }
            const auto& ti = entry.first.tileInfo.tileInfo;

            auto it = bestT.find(ti);
            if (it == bestT.end() || abs(it->second - curT) > abs(ti.t - curT)) {
                bestT[ti] = ti.t;
            }
        }

        for (const auto &entry : tileObjectMap) {
            // IN_SETUP tiles still have full bounds, before visible-tile masks are resolved.
            if (entry.first.state != TileState::VISIBLE) {
                continue;
            }

            const auto& tileInfo = entry.first.tileInfo;
            if (tileInfo.tileInfo.t != bestT[tileInfo.tileInfo]) {
                continue;
            }

            auto const &renderObject = entry.second->getRenderObject();

            if (usesStencilTileMasking()) {
                const auto &mask = tileMaskMap.at(tileInfo);

                mask.getGraphicsObject()->setup(renderingContext);
                renderPassEntries.push_back(
                    RasterRenderPassEntry{{renderObject}, mask.getGraphicsMaskObject(), false});
            } else {
                rasterEntries.emplace_back(entry.first, renderObject);
            }
        }

        if (!rasterEntries.empty()) {
            if (is3D) {
                std::sort(rasterEntries.begin(), rasterEntries.end(), [](const auto &lhs, const auto &rhs) {
                    const auto &leftInfo = lhs.first.tileInfo.tileInfo;
                    const auto &rightInfo = rhs.first.tileInfo.tileInfo;
                    if (leftInfo.zoomIdentifier != rightInfo.zoomIdentifier) {
                        return leftInfo.zoomIdentifier > rightInfo.zoomIdentifier;
                    }
                    return lhs.first.tileInfo < rhs.first.tileInfo;
                });
            }

            std::vector<std::shared_ptr<::RenderObjectInterface>> renderObjects;
            renderObjects.reserve(rasterEntries.size());
            for (const auto &entry : rasterEntries) {
                renderObjects.push_back(entry.second);
            }

            renderPassEntries.push_back(
                RasterRenderPassEntry{std::move(renderObjects), mask, is3D && useRenderPassMaskingFor3d()});
        }

        if (!renderPassEntries.empty()) {
            appendRenderPassesForRasterObjects(newRenderPasses, renderPassEntries, is3D);
        }
    }

    {
        std::lock_guard<std::recursive_mutex> overlayLock(renderPassMutex);
        renderPasses = newRenderPasses;
    }
}

void Tiled2dMapRasterLayer::appendRenderPassesForRasterObjects(
    std::vector<std::shared_ptr<RenderPassInterface>> &renderPasses,
    const std::vector<RasterRenderPassEntry> &renderPassEntries,
    bool is3D) {
    (void)is3D;
    for (const auto &entry : renderPassEntries) {
        auto config = RenderPassConfig(0, entry.isPassMasked, renderTarget, StencilBits::none,
                                       StencilBits::none, StencilBits::none, StencilBits::none);
        auto renderPass = std::make_shared<RenderPass>(config, entry.renderObjects, entry.mask);
        renderPass->setScissoringRect(scissorRect);
        renderPasses.push_back(renderPass);
    }
}

void Tiled2dMapRasterLayer::setCallbackHandler(const std::shared_ptr<Tiled2dMapRasterLayerCallbackInterface> &handler) {
    callbackHandler = handler;
}

void Tiled2dMapRasterLayer::removeCallbackHandler() { callbackHandler = nullptr; }

std::shared_ptr<Tiled2dMapRasterLayerCallbackInterface> Tiled2dMapRasterLayer::getCallbackHandler() { return callbackHandler; }

void Tiled2dMapRasterLayer::setAlpha(float alpha) {
    if (style.opacity == alpha) {
        return;
    }
    style.opacity = alpha;
    setStyle(style);

    if (mapInterface)
        mapInterface->invalidate();
}

float Tiled2dMapRasterLayer::getAlpha() { return style.opacity; }

void Tiled2dMapRasterLayer::setStyle(const ::RasterShaderStyle &style) {
    this->style = style;
    {
        std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);
        for (const auto &tileObject : tileObjectMap) {
            tileObject.second->setStyle(style);
        }
    }

    if (mapInterface)
        mapInterface->invalidate();
}

::RasterShaderStyle Tiled2dMapRasterLayer::getStyle() { return this->style; }

bool Tiled2dMapRasterLayer::onClickConfirmed(const Vec2F &posScreen) {
    auto callbackHandler = this->callbackHandler;
    return (callbackHandler) && callbackHandler->onClickConfirmed(mapInterface->getCamera()->coordFromScreenPosition(posScreen));
}

bool Tiled2dMapRasterLayer::onLongPress(const Vec2F &posScreen) {
    auto callbackHandler = this->callbackHandler;
    return (callbackHandler) && callbackHandler->onLongPress(mapInterface->getCamera()->coordFromScreenPosition(posScreen));
}

void Tiled2dMapRasterLayer::setScissorRect(const std::optional<::RectI> &scissorRect) {
    this->scissorRect = scissorRect;
    generateRenderPasses();
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void Tiled2dMapRasterLayer::setMaskingObject(const std::shared_ptr<::MaskingObjectInterface> &maskingObject) {
    mask = maskingObject;
    generateRenderPasses();
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void Tiled2dMapRasterLayer::setMinZoomLevelIdentifier(std::optional<int32_t> value) {
    Tiled2dMapLayer::setMinZoomLevelIdentifier(value);
}

std::optional<int32_t> Tiled2dMapRasterLayer::getMinZoomLevelIdentifier() { return Tiled2dMapLayer::getMinZoomLevelIdentifier(); }

void Tiled2dMapRasterLayer::setMaxZoomLevelIdentifier(std::optional<int32_t> value) {
    Tiled2dMapLayer::setMaxZoomLevelIdentifier(value);
}

std::optional<int32_t> Tiled2dMapRasterLayer::getMaxZoomLevelIdentifier() { return Tiled2dMapLayer::getMaxZoomLevelIdentifier(); }

void Tiled2dMapRasterLayer::enableAnimations(bool enabled) { animationsEnabled = enabled; }

LayerReadyState Tiled2dMapRasterLayer::isReadyToRenderOffscreen() {
    std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);

    auto sourceReady = Tiled2dMapLayer::isReadyToRenderOffscreen();
    if (sourceReady != LayerReadyState::READY) {
        return sourceReady;
    }

    if (mapInterface && mapInterface->is3d() && !shader &&
        mapInterface->getGraphicsObjectFactory()->supportsHardwareTessellation() && sharedHeightField &&
        sharedHeightField->isSupported() && !sharedHeightField->isUpToDate()) {
        return LayerReadyState::NOT_READY;
    }

    for (auto &to : tileObjectMap) {
        // GPU setup can finish before the source's visibility/mask update reaches this layer.
        if (to.first.state == TileState::IN_SETUP || !to.second->getGraphicsObject()->isReady()) {
            return LayerReadyState::NOT_READY;
        }
    }

    return LayerReadyState::READY;
}

std::shared_ptr<::Tiled2dMapLayerConfig> Tiled2dMapRasterLayer::getConfig() { return layerConfig; }

void Tiled2dMapRasterLayer::setReadyStateListener(const /*not-null*/ std::shared_ptr<::Tiled2dMapReadyStateListener> &listener) {
    readyStateListener = listener;
}

void Tiled2dMapRasterLayer::updateReadyStateListenerIfNeeded() {
    const auto listener = readyStateListener;
    if (!listener) {
        return;
    }
    const auto newState = isReadyToRenderOffscreen();
    if (newState != lastReadyState) {
        listener->stateUpdate(newState);
        lastReadyState = newState;
    }
}

int32_t Tiled2dMapRasterLayer::tileSubdivisionFactor(int32_t tileFactor) const {
    return std::clamp<int64_t>(int64_t(subdivisionFactor) + tileFactor, 0, 5);
}

// Undisplaced tiles only follow the sphere: the configured factor is the upper bound.
int32_t Tiled2dMapRasterLayer::tileSubdivisionFactor(const Tiled2dMapRasterTileInfo &tile) const {
    const auto factor = tileSubdivisionFactor(tile.tessellationFactor);
    if (isDisplacedRaster()) {
        return factor;
    }
    const float scaleOverride = zoomLevelScaleFactorOverride.load();
    TileSphereBoundOptions options;
    if (!std::isnan(scaleOverride)) options.zoomLevelScaleFactor = scaleOverride;
    options.terminalOnAnyLevel = hasTileAvailability.load();
    return tileSphereSubdivisionFactor(mapInterface, layerConfig, tile.tileInfo.tileInfo, factor, options);
}

// Masks of displaced tiles match the displaced mesh; undisplaced masks match the tile quad.
int32_t Tiled2dMapRasterLayer::maskSubdivisionFactor(const Tiled2dMapRasterTileInfo &tile) const {
    return isDisplacedRaster() ? DISPLACED_RASTER_MASK_SUBDIVISION_FACTOR : tileSubdivisionFactor(tile);
}

void Tiled2dMapRasterLayer::set3dSubdivisionFactor(int32_t factor) {
    {
        std::lock_guard<std::recursive_mutex> lock(updateMutex);
        if (subdivisionFactor == factor) return;
        subdivisionFactor = factor;
    }
    refreshTileSubdivision();
}

void Tiled2dMapRasterLayer::refreshTileSubdivision() {
    std::lock_guard<std::recursive_mutex> lock(updateMutex);
    if (mapInterface && mapInterface->is3d()) {
        for (const auto &[tile, object] : tilesToSetup) {
            auto &pending = pendingTileGraphics[tile.tileInfo];
            pending.object = object;
            pending.subdivision = tileSubdivisionFactor(tile);
        }
        for (const auto &[tile, object] : tileObjectMap) {
            auto &pending = pendingTileGraphics[tile.tileInfo];
            pending.object = object;
            pending.subdivision = tileSubdivisionFactor(tile);
            tilesToSetup.emplace_back(tile, object);
        }
        auto self = std::static_pointer_cast<Tiled2dMapRasterLayer>(shared_from_this());
        WeakActor<Tiled2dMapRasterLayer>(mailbox, self)
            .messagePrecisely(MailboxDuplicationStrategy::replaceNewest, MailboxExecutionEnvironment::graphics,
                              MFN(&Tiled2dMapRasterLayer::setupTiles));
        // stencil masks are rebuilt from the republished tiles, their hash includes the subdivision
        std::lock_guard<std::recursive_mutex> sourcesLock(sourcesMutex);
        for (const auto &sourceInterface : sourceInterfaces) {
            sourceInterface.message(MFN(&Tiled2dMapSourceInterface::notifyTilesUpdates));
        }
        mapInterface->invalidate();
    }
}

void Tiled2dMapRasterLayer::setBlendMode(::BlendMode blendMode) {
    this->blendMode = blendMode;
    if (shader) {
        shader->setBlendMode(rendering ? rendering->getBlendMode() : blendMode);
    }
    {
        std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);
        for (const auto &tileObject : tileObjectMap) {
            auto shader = tileObject.second->getShader();
            if (shader) {
                shader->setBlendMode(rendering ? rendering->getBlendMode() : blendMode);
            }
        }
    }
}


void Tiled2dMapRasterLayer::setMinMagFilter(TextureFilterType filterType) {
    textureFilterType = filterType;
}

void Tiled2dMapRasterLayer::setUseMaskTileGeometry(bool enabled) {
    std::lock_guard<std::recursive_mutex> lock(updateMutex);
    if (useMaskTileGeometry == enabled) {
        return;
    }

    useMaskTileGeometry = enabled;
    setSourceMaskTileGeometryTileSelectionOptimization(usesMaskTileGeometry());

    resetTileGraphics();

    if (mapInterface) {
        auto castedMe = std::static_pointer_cast<Tiled2dMapRasterLayer>(shared_from_this());
        auto selfActor = WeakActor<Tiled2dMapRasterLayer>(mailbox, castedMe);
        selfActor.messagePrecisely(MailboxDuplicationStrategy::replaceNewest, MailboxExecutionEnvironment::graphics,
                                   MFN(&Tiled2dMapRasterLayer::setupTiles));

        if (usesTerrainTileGeometry() && terrainConsumer) {
            selfActor.messagePrecisely(MailboxDuplicationStrategy::replaceNewest, MailboxExecutionEnvironment::graphics,
                                       MFN(&Tiled2dMapRasterLayer::onTilesUpdated),
                                       layerConfig->getLayerName(), terrainConsumer->currentTiles());
        } else {
            for (const auto &sourceInterface : sourceInterfaces) {
                sourceInterface.message(MFN(&Tiled2dMapSourceInterface::notifyTilesUpdates));
            }
        }

        generateRenderPasses();
        mapInterface->invalidate();
    }
}

void Tiled2dMapRasterLayer::resetTileGraphics() {
    {
        std::lock_guard<std::recursive_mutex> overlayLock(updateMutex);
        for (const auto &tileEntry : tileObjectMap) {
            tilesToClean.emplace_back(tileEntry.first, tileEntry.second);
        }
        for (const auto &maskEntry : tileMaskMap) {
            obsoleteMaskObjects.emplace_back(maskEntry.second.getGraphicsMaskObject());
        }
        tileObjectMap.clear();
        tileMaskMap.clear();
        tileGeometryMaskHashes.clear();
        appliedTileSubdivisionFactors.clear();
        pendingTileGraphics.clear();
        tileStateUpdates.clear();
        tilesToSetup.clear();
    }
}

void Tiled2dMapRasterLayer::applyTileAvailability(const std::shared_ptr<::TavIndexInterface> &availability) {
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    tileAvailability = availability;
    for (const auto &sourceInterface : sourceInterfaces) {
        sourceInterface.message(MFN(&Tiled2dMapSourceInterface::setTileAvailability), tileAvailability);
    }
    if (hasTileAvailability.exchange(availability != nullptr) != (availability != nullptr) && mailbox) {
        auto self = std::static_pointer_cast<Tiled2dMapRasterLayer>(shared_from_this());
        WeakActor<Tiled2dMapRasterLayer>(mailbox, self).message(MFN(&Tiled2dMapRasterLayer::refreshTileSubdivision));
    }
}

void Tiled2dMapRasterLayer::setTileAvailability(const std::shared_ptr<TavIndexInterface> &availability) {
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    ++tileAvailabilityRequestGeneration;
    applyTileAvailability(availability);
}

void Tiled2dMapRasterLayer::setTileAvailabilityUrl(const std::optional<std::string> &url) {
    uint64_t generation;
    {
        std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
        generation = ++tileAvailabilityRequestGeneration;
        applyTileAvailability(nullptr);
    }
    if (!url || url->empty()) return;

    const std::weak_ptr<Tiled2dMapRasterLayer> weakSelf =
        std::static_pointer_cast<Tiled2dMapRasterLayer>(shared_from_this());
    try {
        LoaderHelper::loadDataAsync(*url, std::nullopt, tileLoaders).then(
            [weakSelf, generation](djinni::Future<DataLoaderResult> result) {
                std::shared_ptr<TavIndexInterface> index;
                try {
                    const auto response = result.get();
                    if (response.status == LoaderStatus::OK && response.data) {
                        index = TavIndexInterface::parse(*response.data);
                    }
                } catch (const std::exception &error) {
                    LogError <<= std::string("Raster availability: ") + error.what();
                }
                const auto self = weakSelf.lock();
                if (!self) return;
                std::lock_guard<std::recursive_mutex> lock(self->sourcesMutex);
                if (generation != self->tileAvailabilityRequestGeneration) return;
                if (index) {
                    self->applyTileAvailability(index);
                } else {
                    LogError <<= "Could not load raster availability; tiles will be discovered by request";
                }
            });
    } catch (const std::exception &error) {
        LogError <<= std::string("Could not start raster availability request: ") + error.what();
    }
}

void Tiled2dMapRasterLayer::setTileLoadingPaused(bool paused) {
    {
        std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
        for (const auto &sourceInterface : sourceInterfaces) {
            sourceInterface.message(MFN(&Tiled2dMapSourceInterface::setTileLoadingPaused), paused);
        }
    }

    if (!paused && mapInterface) {
        auto camera = std::dynamic_pointer_cast<MapCameraInterface>(mapInterface->getCamera());
        if (camera) {
            camera->notifyListenerBoundsChange();
        }
    }
}

void Tiled2dMapRasterLayer::setZoomLevelScaleFactor(float value) {
    if (zoomLevelScaleFactorOverride.exchange(value) != value) {
        auto self = std::static_pointer_cast<Tiled2dMapRasterLayer>(shared_from_this());
        WeakActor<Tiled2dMapRasterLayer>(mailbox, self).message(MFN(&Tiled2dMapRasterLayer::refreshTileSubdivision));
    }
    {
        std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
        for (const auto &sourceInterface : sourceInterfaces) {
            sourceInterface.message(MFN(&Tiled2dMapSourceInterface::setZoomLevelScaleFactor), value);
        }
    }

    if (mapInterface) {
        auto camera = std::dynamic_pointer_cast<MapCameraInterface>(mapInterface->getCamera());
        if (camera) {
            camera->notifyListenerBoundsChange();
        }
    }
}

std::shared_ptr<RasterShaderInterface> Tiled2dMapRasterLayer::createRenderingShaderForTile(
    const RectCoord &bounds, bool is3D, bool hardwareTessellation, bool useGeometryMask, float tileOverlap) {
    const bool displaced = isDisplacedRaster();
    return rendering->createShader(bounds, is3D, displaced, hardwareTessellation, useGeometryMask, tileOverlap);
}

std::shared_ptr<RasterShaderInterface> Tiled2dMapRasterLayer::createRasterShaderForTile(
    const std::shared_ptr<ShaderFactoryInterface> &shaderFactory,
    const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsFactory,
    bool is3D, bool useGeometryMask) {
    if (is3D && graphicsFactory->supportsHardwareTessellation() && sharedTerrainActive) {
        return visualizeSampling ? shaderFactory->createQuadTessellatedDisplacedSamplingVisualizationShader()
                                 : shaderFactory->createQuadTessellatedDisplacedShader();
    }
    if (visualizeSampling) {
        if (is3D && graphicsFactory->supportsHardwareTessellation()) {
            return shaderFactory->createQuadTessellatedSamplingVisualizationShader();
        }
        if (is3D && !useGeometryMask) {
            return shaderFactory->createUnitSphereRasterSamplingVisualizationShader();
        }
        return shaderFactory->createRasterSamplingVisualizationShader();
    }
    if (is3D && graphicsFactory->supportsHardwareTessellation()) {
        return shaderFactory->createQuadTessellatedShader();
    }
    if (is3D && !useGeometryMask) {
        return shaderFactory->createUnitSphereRasterShader();
    }
    return shaderFactory->createRasterShader();
}

std::shared_ptr<RasterShaderInterface> Tiled2dMapRasterLayer::createRasterShaderForTileWithBounds(
    const RectCoord &, const std::shared_ptr<ShaderFactoryInterface> &shaderFactory,
    const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsFactory,
    bool is3D, bool useGeometryMask) {
    return createRasterShaderForTile(shaderFactory, graphicsFactory, is3D, useGeometryMask);
}

std::shared_ptr<Quad2dInterface> Tiled2dMapRasterLayer::createQuadForTile(
    const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsFactory,
    const std::shared_ptr<RasterShaderInterface> &rasterShader,
    bool is3D) {
    if (is3D && graphicsFactory->supportsHardwareTessellation()) {
        if (sharedTerrainActive) {
            return graphicsFactory->createQuadTessellatedDisplaced(rasterShader->asShaderProgramInterface());
        }
        return graphicsFactory->createQuadTessellated(rasterShader->asShaderProgramInterface());
    }
    return graphicsFactory->createQuad(rasterShader->asShaderProgramInterface());
}

void Tiled2dMapRasterLayer::loadTileTextures(const std::shared_ptr<Textured2dLayerObject> &tileObject,
                                             const std::shared_ptr<RenderingContextInterface> &renderingContext,
                                             const Tiled2dMapRasterTileInfo &tileInfo) {
    tileObject->loadTexture(renderingContext, tileInfo.textureHolder);
}

bool Tiled2dMapRasterLayer::useRenderPassMaskingFor3d() const {
    return !sharedTerrainActive;
}

bool Tiled2dMapRasterLayer::usesTerrainTileGeometry() const { return false; }

void Tiled2dMapRasterLayer::onMapTerrainChanged() {
    std::lock_guard<std::recursive_mutex> lock(updateMutex);
    const auto map = mapInterface;
    if (!map) return;
    const auto newField = terrainConsumer ? terrainConsumer->heightField() : nullptr;
    const bool geometrySourceChanged = usesTerrainTileGeometry() && sharedHeightField != newField;
    sharedHeightField = newField;
    const bool active = map->is3d() && !shader && map->getGraphicsObjectFactory()->supportsHardwareTessellation() &&
                        sharedHeightField && sharedHeightField->isSupported();
    // Style raster sources on terrain get the same provider from their vector layer.
    const auto newElevationProvider = active && terrainConsumer ? terrainConsumer->elevationProvider() : nullptr;
    if (rasterSource && newElevationProvider != selectionElevationProvider) {
        selectionElevationProvider = newElevationProvider;
        rasterSource.syncAccess([&newElevationProvider](const auto &source) {
            source->setTerrainElevationProvider(newElevationProvider);
        });
    }
    if (sharedTerrainActive != active || geometrySourceChanged) {
        sharedTerrainActive = active;
        VectorSet<Tiled2dMapRasterTileInfo> tiles;
        if (usesTerrainTileGeometry()) {
            if (terrainConsumer) tiles = terrainConsumer->currentTiles();
        } else if (rasterSource) {
            rasterSource.syncAccess([this, active, &tiles](const auto &source) {
                source->setDisplacedTerrainTileSelectionEnabled(active);
                source->setMaskTileGeometryTileSelectionOptimizationEnabled(usesMaskTileGeometry());
                tiles = source->getCurrentTiles();
            });
        }
        // Finish cleanup before recreating tiles with the same IDs in the new pipeline.
        resetTileGraphics();
        setupTiles();
        if (usesTerrainTileGeometry() || rasterSource) {
            onTilesUpdated(layerConfig->getLayerName(), std::move(tiles));
            setupTiles();
        } else {
            std::lock_guard<std::recursive_mutex> sourceLock(sourcesMutex);
            for (const auto &source : sourceInterfaces) {
                source.message(MFN(&Tiled2dMapSourceInterface::notifyTilesUpdates));
            }
        }
    }
    applySharedTerrainToTiles();
}

void Tiled2dMapRasterLayer::applySharedTerrainToTile(const std::shared_ptr<Textured2dLayerObject> &tileObject,
                                                     const ::RectCoord &bounds) {
    const auto map = mapInterface;
    if (!map || !sharedTerrainActive ||
        !map->getGraphicsObjectFactory()->supportsHardwareTessellation()) {
        return;
    }
    const auto field = sharedHeightField;
    const bool draped = field && field->hasContent() && field->hasCoverage(bounds);
    tileObject->setTerrainDisplacement(draped, 0.0f);
    // Raster surfaces must record their actual depth for nearest-surface self-occlusion.
    // A large read-only tolerance lets hidden rear tiles overwrite foreground ridges.
    if (!rendering) {
        // Rendering modes own their depth policy; overlays must retain read-only depth.
        tileObject->setDrapedDepth(true, 0.0f);
    }
}

void Tiled2dMapRasterLayer::applySharedTerrainToMask(const std::shared_ptr<PolygonMaskObject> &tileMask,
                                                     const ::RectCoord &bounds) {
    const auto map = mapInterface;
    if (!map || !sharedTerrainActive ||
        !map->getGraphicsObjectFactory()->supportsHardwareTessellation()) {
        return;
    }
    const auto field = sharedHeightField;
    tileMask->setTerrainDisplacement(field && field->hasContent() && field->hasCoverage(bounds), 0.0f);
}

void Tiled2dMapRasterLayer::applySharedTerrainToTiles() {
    const auto map = mapInterface;
    if (!map || !sharedTerrainActive ||
        !map->getGraphicsObjectFactory()->supportsHardwareTessellation()) {
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(updateMutex);
        for (const auto &[tile, tileObject] : tileObjectMap) {
            if (!tileObject) continue;
            const auto &bounds = tile.tileInfo.tileInfo.bounds;
            applySharedTerrainToTile(tileObject, bounds);
            const auto mask = tileMaskMap.find(tile.tileInfo);
            if (mask != tileMaskMap.end() && mask->second.getMaskObject()) {
                applySharedTerrainToMask(mask->second.getMaskObject(), bounds);
            }
        }
    }
    // Field callbacks run while building the current frame; no extra frame is needed.
    updateReadyStateListenerIfNeeded();
}

void Tiled2dMapRasterLayer::setSourceMaskTileGeometryTileSelectionOptimization(bool enabled) {
    if (!usesTerrainTileGeometry()) {
        rasterSource.message(MFN(&Tiled2dMapRasterSource::setMaskTileGeometryTileSelectionOptimizationEnabled), enabled);
    }
}

bool Tiled2dMapRasterLayer::usesTerrainEdgeGeometry() const {
    // Multiplicative overlays must shade each surface once. Terrain skirts and
    // expanded mask edges would multiply the colour again along tile boundaries.
    return !rendering || rendering->getBlendMode() != BlendMode::MULTIPLY;
}

float Tiled2dMapRasterLayer::tileRenderOverlap(bool is3D, bool geometryMask) const {
    return geometryMask && (!is3D || !usesTerrainEdgeGeometry()) ? 0.0f : RASTER_TILE_RENDER_OVERLAP_FACTOR;
}

bool Tiled2dMapRasterLayer::usesMaskTileGeometry() const {
    return useMaskTileGeometry.value_or(sharedTerrainActive) && layerConfig->getZoomInfo().maskTile;
}

bool Tiled2dMapRasterLayer::usesStencilTileMasking() const {
    return layerConfig->getZoomInfo().maskTile && !usesMaskTileGeometry();
}

void Tiled2dMapRasterLayer::setRendering(const std::shared_ptr<RasterRenderingInterface> &value) {
    std::lock_guard<std::recursive_mutex> lock(updateMutex);
    if (mapInterface) throw std::logic_error("Set raster rendering before adding the layer to a map");
    rendering = value;
}
