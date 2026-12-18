/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorSourceSymbolDataManager.h"
#include "CoordinatesUtil.h"
#include "DateHelper.h"
#include "Tiled2dMapVectorLayer.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "RenderPass.h"
#include "Matrix.h"
#include "StretchShaderInfo.h"
#include "Quad2dInstancedInterface.h"
#include "RenderObject.h"
#include "MapCamera3dInterface.h"

#include "TrigonometryLUT.h"

#include <algorithm>

Tiled2dMapVectorSourceSymbolDataManager::Tiled2dMapVectorSourceSymbolDataManager(const WeakActor<Tiled2dMapVectorLayer> &vectorLayer,
                                                                                 const std::shared_ptr<VectorMapDescription> &mapDescription,
                                                                                 const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                                                                 const std::string &source,
                                                                                 const Actor<FontProviderManager> &fontProviderManager,
                                                                                 const WeakActor<Tiled2dMapVectorSource> &vectorSource,
                                                                                 const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager,
                                                                                 const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate)
        : Tiled2dMapVectorSourceDataManager(vectorLayer, mapDescription, layerConfig, source, {}, featureStateManager),
        vectorSource(vectorSource), fontProviderManager(fontProviderManager),
        animationCoordinatorMap(std::make_shared<SymbolAnimationCoordinatorMap>()),
        symbolDelegate(symbolDelegate)
{

    for (const auto &layer: mapDescription->layers) {
        if (layer->getType() == VectorLayerType::symbol && layer->source == source) {
            layerDescriptions.insert({layer->identifier, std::static_pointer_cast<SymbolVectorLayerDescription>(layer)});
            if (layer->isInteractable(EvaluationContext(0.0, 0.0, std::make_shared<FeatureContext>(), featureStateManager))) {
                interactableLayers.insert(layer->identifier);
            }
        }
    }
}

void Tiled2dMapVectorSourceSymbolDataManager::onAdded(const std::weak_ptr<::MapInterface> &mapInterface) {
    Tiled2dMapVectorSourceDataManager::onAdded(mapInterface);
    textHelper.setMapInterface(mapInterface);
}

void Tiled2dMapVectorSourceSymbolDataManager::onRemoved() {
    Tiled2dMapVectorSourceDataManager::onRemoved();
    mapInterface = std::weak_ptr<MapInterface>();
    receivedTileUpdate = false;
    // Clear (on GLThread!) and remove all symbol groups - they're dependant on the mapInterface
}

void Tiled2dMapVectorSourceSymbolDataManager::forEachSymbolGroup(
    const std::function<void(const Actor<Tiled2dMapVectorSymbolGroup> &)> &visit) {
    for (const auto &[tile, symbols] : tileSymbolGroupMap) {
        for (const auto &[layer, groups] : symbols.layers) for (const auto &group : std::get<1>(groups)) visit(group);
    }
    for (const auto &state : symbolStates) {
        for (const auto &appearance : state->appearances) if (appearance->group) visit(appearance->group);
    }
}

void Tiled2dMapVectorSourceSymbolDataManager::pause() {
    forEachSymbolGroup([](const auto &group) { group.syncAccess([](const auto &group) { group->pause(); }); });
}

void Tiled2dMapVectorSourceSymbolDataManager::resume() {
    const auto map = mapInterface.lock();
    const auto context = map ? map->getRenderingContext() : nullptr;
    if (!context) return;
    forEachSymbolGroup([&](const auto &group) { group.syncAccess([&](const auto &group) { group->resume(context); }); });
}

void Tiled2dMapVectorSourceSymbolDataManager::setup() {
    // no additional operations needed
}

void Tiled2dMapVectorSourceSymbolDataManager::clear() {
    forEachSymbolGroup([](const auto &group) { group.syncAccess([](const auto &group) { group->clearGraphics(); }); });
    for (const auto &state : symbolStates) {
        for (const auto &object : getSymbolsForState(state->style->identifier, state->feature->identifier, false, state->originalTile())) {
            object->setStateManager(featureStateManager);
            object->setStateHidden(false);
        }
    }
    symbolStates.clear();
    retainedSymbols.clear();
    retainedSymbolGroups.clear();
    symbolStatesDirty = true;
    symbolStateRenderPassesDirty = true;
}

LayerReadyState Tiled2dMapVectorSourceSymbolDataManager::isReadyToRenderOffscreen() {
    if (hasPendingSymbolTileHandoff() || hasPendingSymbolStates() || !receivedTileUpdate || !mailbox || !mailbox->isEmpty()) return LayerReadyState::NOT_READY;
    for (const auto &[tileInfo, symbols] : tileSymbolGroupMap) {
        for (const auto &[layerIdentifier, groups] : symbols.layers) {
            if (!std::get<0>(groups).graphicsReady) return LayerReadyState::NOT_READY;
        }
    }
    return LayerReadyState::READY;
}

void Tiled2dMapVectorSourceSymbolDataManager::setAlpha(float alpha) {
    this->alpha = alpha;
    forEachSymbolGroup([&](const auto &group) {
        group.message(MailboxDuplicationStrategy::replaceNewest, MFN(&Tiled2dMapVectorSymbolGroup::setAlpha), alpha);
    });
}

void Tiled2dMapVectorSourceSymbolDataManager::updateLayerDescriptions(std::vector<Tiled2dMapVectorLayerUpdateInformation> layerUpdates) {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }

    for (const auto layerUpdate: layerUpdates) {
        if (layerUpdate.layerDescription->source != source || layerUpdate.layerDescription->getType() != VectorLayerType::symbol) {
            continue;
        }

        auto oldStyle = std::static_pointer_cast<SymbolVectorLayerDescription>(layerUpdate.oldLayerDescription);
        auto castedDescription = std::static_pointer_cast<SymbolVectorLayerDescription>(layerUpdate.layerDescription);

        bool iconWasAdded = false;

        if (oldStyle->style.hasIconImagePotentially() != castedDescription->style.hasIconImagePotentially() &&  oldStyle->style.hasIconImagePotentially() == false) {
            iconWasAdded = true;
        }

        symbolStatesDirty = true;
        layerDescriptions.erase(layerUpdate.layerDescription->identifier);
        layerDescriptions.insert({layerUpdate.layerDescription->identifier, castedDescription});

        if (layerUpdate.needsTileReplace || iconWasAdded) {
            reloadLayerContent({{layerUpdate.layerDescription->sourceLayer, layerUpdate.layerDescription->identifier}});
        } else {
            for (const auto &[tileInfo, symbols]: tileSymbolGroupMap) {
                auto const groupsIt = symbols.layers.find(layerUpdate.layerDescription->identifier);
                if (groupsIt != symbols.layers.end()) {
                    for (const auto &group: std::get<1>(groupsIt->second)) {
                        group.messagePrecisely(MailboxDuplicationStrategy::replaceNewest, MailboxExecutionEnvironment::graphics,
                                               MFN(&Tiled2dMapVectorSymbolGroup::updateLayerDescription), castedDescription);
                    }
                }
            }

            mapInterface->invalidate();
        }

    }
}


void Tiled2dMapVectorSourceSymbolDataManager::updateLayerDescription(std::shared_ptr<VectorLayerDescription> layerDescription,
                                                                     int32_t legacyIndex,
                                                                     bool needsTileReplace) {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }

    if (layerDescription->source != source || layerDescription->getType() != VectorLayerType::symbol) {
        return;
    }

    auto oldStyle = layerDescriptions.at(layerDescription->identifier);
    auto castedDescription = std::static_pointer_cast<SymbolVectorLayerDescription>(layerDescription);

    bool iconWasAdded = false;

    if (oldStyle->style.hasIconImagePotentially() != castedDescription->style.hasIconImagePotentially() &&  oldStyle->style.hasIconImagePotentially() == false) {
        iconWasAdded = true;
    }

    symbolStatesDirty = true;
    layerDescriptions.erase(layerDescription->identifier);
    layerDescriptions.insert({layerDescription->identifier, castedDescription});

    if (needsTileReplace || iconWasAdded) {
        reloadLayerContent({{layerDescription->sourceLayer, layerDescription->identifier}});
    } else {
        for (const auto &[tileInfo, symbols]: tileSymbolGroupMap) {
            auto const groupsIt = symbols.layers.find(layerDescription->identifier);
            if (groupsIt != symbols.layers.end()) {
                for (const auto &group: std::get<1>(groupsIt->second)) {
                    group.messagePrecisely(MailboxDuplicationStrategy::replaceNewest, MailboxExecutionEnvironment::graphics,
                                           MFN(&Tiled2dMapVectorSymbolGroup::updateLayerDescription), castedDescription);
                }
            }
        }

        mapInterface->invalidate();
    }
}

void Tiled2dMapVectorSourceSymbolDataManager::reloadLayerContent(const std::vector<SymbolLayerReload> &layers) {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }

    {
        std::lock_guard<std::recursive_mutex> updateLock(updateMutex);
        for (const auto &[sourceLayer, layerIdentifier, rebuildRetained] : layers) {
            if (rebuildRetained) {
                for (const auto &state : symbolStates) {
                    if (state->style->identifier == layerIdentifier) state->needsRebuild = true;
                }
            }
            for (auto &[tile, symbols] : tileSymbolGroupMap) {
                const auto old = symbols.layers.find(layerIdentifier);
                if (old != symbols.layers.end()) {
                    const auto &[readiness, objects] = old->second;
                    if (readiness.graphicsReady) tilesToClear.insert(tilesToClear.end(), objects.begin(), objects.end());
                    symbols.layers.erase(old);
                }
                if (requestedTileStates.contains(tile)) buildSymbolLayer(tile, symbols, sourceLayer, layerIdentifier);
            }
        }
    }

    invalidateSymbolTiles();

    mapInterface->invalidate();

}

void Tiled2dMapVectorSourceSymbolDataManager::refreshLayerStyle(const std::vector<std::string> &layerIdentifiers) {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }

    std::lock_guard<std::recursive_mutex> updateLock(updateMutex);
    for (const auto &layerIdentifier: layerIdentifiers) {
        const auto &descriptionIt = layerDescriptions.find(layerIdentifier);
        if (descriptionIt == layerDescriptions.end()) {
            continue;
        }
        for (const auto &[tileInfo, symbols]: tileSymbolGroupMap) {
            const auto groupsIt = symbols.layers.find(layerIdentifier);
            if (groupsIt == symbols.layers.end()) {
                continue;
            }
            for (const auto &group: std::get<1>(groupsIt->second)) {
                group.messagePrecisely(MailboxDuplicationStrategy::replaceNewest, MailboxExecutionEnvironment::graphics,
                                       MFN(&Tiled2dMapVectorSymbolGroup::updateLayerDescription), descriptionIt->second);
            }
        }
    }

    mapInterface->invalidate();
}

void Tiled2dMapVectorSourceSymbolDataManager::onVectorTilesUpdated(const std::string &sourceName, VectorSet<Tiled2dMapVectorTileInfo> currentTileInfos) {
    receivedTileUpdate = true;
    if (updateFlag.test_and_set()) {
        return;
    }

    symbolStatesDirty = true;

    auto mapInterface = this->mapInterface.lock();
    if (mapInterface) mapInterface->invalidate();
    auto graphicsFactory = mapInterface ? mapInterface->getGraphicsObjectFactory() : nullptr;
    auto shaderFactory = mapInterface ? mapInterface->getShaderFactory() : nullptr;
    if (!graphicsFactory || !shaderFactory) {
        updateFlag.clear();
        return;
    }

    std::lock_guard<std::recursive_mutex> updateLock(updateMutex);
    updateFlag.clear();
    std::unordered_map<Tiled2dMapVersionedTileInfo, TileState> requestedStates;
    requestedStates.reserve(currentTileInfos.size());
    for (const auto &tile : currentTileInfos) {
        requestedStates.emplace(tile.tileInfo, tile.state);
        const auto [tileIt, inserted] = tileSymbolGroupMap.try_emplace(tile.tileInfo, SymbolTile{tile.layerFeatureMaps, {}});
        if (!inserted) continue;
        for (const auto &[identifier, layer] : layerDescriptions) {
            buildSymbolLayer(tile.tileInfo, tileIt->second, layer->sourceLayer, identifier);
        }
    }
    if (requestedStates != requestedTileStates) {
        requestedTileStates = std::move(requestedStates);
        invalidateSymbolTiles();
    }
}

void Tiled2dMapVectorSourceSymbolDataManager::buildSymbolLayer(const Tiled2dMapVersionedTileInfo &tile, SymbolTile &symbols,
                                                               const std::string &sourceLayer, const std::string &identifier) {
    const auto features = symbols.features->find(sourceLayer);
    if (features == symbols.features->end()) return;
    auto groups = createSymbolGroups(tile, identifier, features->second);
    if (groups.empty()) return;
    auto &[readiness, objects] = symbols.layers[identifier];
    readiness.addPendingGroups(groups.size());
    objects = std::move(groups);
}

std::vector<Actor<Tiled2dMapVectorSymbolGroup>> Tiled2dMapVectorSourceSymbolDataManager::createSymbolGroups(const Tiled2dMapVersionedTileInfo &tileInfo,
                                                                                                            const std::string &layerIdentifier,
                                                                                                            std::shared_ptr<std::vector<Tiled2dMapVectorTileInfo::FeatureTuple>> features) {
    auto selfActor = WeakActor(mailbox, weak_from_this());
    std::vector<Actor<Tiled2dMapVectorSymbolGroup>> symbolGroups = {};
    uint32_t numFeatures = features ? (uint32_t) features->size() : 0;
    for (uint32_t featuresBase = 0; featuresBase < numFeatures; featuresBase += maxNumFeaturesPerGroup) {
        auto mailbox = std::make_shared<Mailbox>(mapInterface.lock()->getScheduler());
        Actor<Tiled2dMapVectorSymbolGroup> symbolGroupActor = Actor<Tiled2dMapVectorSymbolGroup>(mailbox,
                                                                                                 featuresBase, // unique within tile
                                                                                                 mapInterface,
                                                                                                 vectorLayer.unsafe(),
                                                                                                 layerConfig,
                                                                                                 fontProviderManager.weakActor<FontProvider>(),
                                                                                                 tileInfo,
                                                                                                 layerIdentifier,
                                                                                                 layerDescriptions.at(
                                                                                                         layerIdentifier),
                                                                                                 featureStateManager,
                                                                                                 symbolDelegate);
        symbolGroupActor.message(MFN(&Tiled2dMapVectorSymbolGroup::initialize), features, featuresBase,
                                 std::min(featuresBase + maxNumFeaturesPerGroup, numFeatures) - featuresBase,
                                 animationCoordinatorMap, selfActor, alpha);
        symbolGroups.push_back(symbolGroupActor);
    }
    return symbolGroups;
}

void Tiled2dMapVectorSourceSymbolDataManager::onSymbolGroupInitialized(bool success, const Tiled2dMapVersionedTileInfo &tileInfo,
                                                                       const std::string &layerIdentifier,
                                                                       const WeakActor<Tiled2dMapVectorSymbolGroup> &symbolGroup) {
    const auto group = symbolGroup.unsafe().lock();
    if (!group) return;

    const auto tileIt = tileSymbolGroupMap.find(tileInfo);
    if (tileIt == tileSymbolGroupMap.end()) return;
    const auto layerIt = tileIt->second.layers.find(layerIdentifier);
    if (layerIt == tileIt->second.layers.end()) return;

    auto &groups = std::get<1>(layerIt->second);
    const auto groupIt = std::find_if(groups.begin(), groups.end(), [&group](const auto &current) {
        return current.unsafe() == group;
    });
    if (groupIt == groups.end()) return;

    const bool isLast = std::get<0>(layerIt->second).finishInitializingGroup();
    if (!success) groups.erase(groupIt);
    if (isLast) {
        auto selfActor = WeakActor(mailbox, weak_from_this());
        selfActor.message(MailboxExecutionEnvironment::graphics,
                          MFN(&Tiled2dMapVectorSourceSymbolDataManager::setupSymbolGroups), tileInfo, layerIdentifier);
    }
}

void Tiled2dMapVectorSourceSymbolDataManager::setupSymbolGroups(const Tiled2dMapVersionedTileInfo &tileInfo, const std::string &layerIdentifier) {
    auto tileIt = tileSymbolGroupMap.find(tileInfo);
    if (tileIt == tileSymbolGroupMap.end()) {
        return;
    }
    auto layerIt = tileIt->second.layers.find(layerIdentifier);
    if (layerIt == tileIt->second.layers.end()) {
        return;
    }

    auto &readiness = std::get<0>(layerIt->second);
    if (!readiness.isInitialized() || readiness.graphicsReady) return;

    for (const auto &symbolGroup: std::get<1>(layerIt->second)) {
        symbolGroup.syncAccess([&](auto group){
            group->setupObjects(sprites);
            group->placedInCache();
        });
    }
    // Geometry can make this tile visible while symbol groups are still being built.
    readiness.graphicsReady = true;
    symbolStatesDirty = true;
    // New groups need the current height even when the DEM revision is unchanged.
    appliedTerrainRevisions.erase(tileInfo);
    const uint64_t revision = elevationProvider ? elevationProvider->getRevision() : 0;
    refreshTerrainReaderForRevision(revision);
    applyElevationToTile(tileInfo, revision);
    invalidateSymbolTiles();
}

void Tiled2dMapVectorSourceSymbolDataManager::setElevationProvider(
    const std::shared_ptr<Tiled2dMapElevationProvider> &provider) {
    if (elevationProvider == provider) return;
    Tiled2dMapVectorSourceDataManager::setElevationProvider(provider);
    terrainElevationReader = provider ? makeTerrainElevationReader({provider}) : nullptr;
    terrainReaderRevision = provider ? std::optional<uint64_t>(provider->getRevision()) : std::nullopt;
    appliedTerrainRevisions.clear();
}

void Tiled2dMapVectorSourceSymbolDataManager::onElevationTilesUpdated() {
    const uint64_t revision = elevationProvider ? elevationProvider->getRevision() : 0;
    refreshTerrainReaderForRevision(revision);
    bool heightsChanged = false;
    for (const auto &[tileInfo, symbols] : tileSymbolGroupMap) {
        heightsChanged |= applyElevationToTile(tileInfo, revision);
    }
    for (auto it = appliedTerrainRevisions.begin(); it != appliedTerrainRevisions.end();) {
        it = tileSymbolGroupMap.count(it->first) > 0 ? std::next(it) : appliedTerrainRevisions.erase(it);
    }
    // Group updates above finish before collision placement is invalidated. The next
    // layer frame uploads changed symbol buffers before it runs the collision pass.
    if (heightsChanged) vectorLayer.message(MFN(&Tiled2dMapVectorLayer::invalidateCollisionState));
}

void Tiled2dMapVectorSourceSymbolDataManager::refreshTerrainReaderForRevision(uint64_t revision) {
    if (elevationProvider && terrainReaderRevision != revision) {
        // A new reader identity marks changed live DEM data for groups and line caches.
        terrainElevationReader = makeTerrainElevationReader({elevationProvider});
        terrainReaderRevision = revision;
    }
}

bool Tiled2dMapVectorSourceSymbolDataManager::applyElevationToTile(
    const Tiled2dMapVersionedTileInfo &tileInfo, uint64_t revision) {
    auto tileIt = tileSymbolGroupMap.find(tileInfo);
    if (tileIt == tileSymbolGroupMap.end()) return false;
    const auto applied = appliedTerrainRevisions.find(tileInfo);
    if (applied != appliedTerrainRevisions.end() && applied->second == revision) return false;

    // A live reader reports NaN for missing DEM samples. Keep it active even when no
    // DEM tile currently covers this vector tile, so symbols can hide consistently.
    bool allGroupsInitialized = true;
    bool appliedToGroup = false;
    for (const auto &[layerIdentifier, symbolGroups] : tileIt->second.layers) {
        if (!std::get<0>(symbolGroups).isInitialized()) {
            // Initialization holds the group mailbox while creating graphics objects.
            // In WebGL those calls need the browser thread, so waiting for that
            // mailbox here would deadlock. setupSymbolGroups retries this tile
            // after the remaining groups have finished initialization.
            allGroupsInitialized = false;
            continue;
        }
        for (const auto &symbolGroup : std::get<1>(symbolGroups)) {
            symbolGroup.syncAccess([&](const auto &group) {
                group->setTerrainElevationReader(terrainElevationReader);
            });
            appliedToGroup = true;
        }
    }
    if (allGroupsInitialized) appliedTerrainRevisions[tileInfo] = revision;
    return appliedToGroup;
}

void Tiled2dMapVectorSourceSymbolDataManager::invalidateSymbolTiles() {
    symbolTilesDirty = true;
    vectorLayer.message(MFN(&Tiled2dMapVectorLayer::invalidateCollisionState));
}

bool Tiled2dMapVectorSourceSymbolDataManager::prepareSymbolTileHandoff() {
    if (!symbolHandoffPending && symbolTilesDirty) {
        selectSymbolGroups();
        symbolHandoffPending = true;
    }
    return symbolHandoffPending;
}

void Tiled2dMapVectorSourceSymbolDataManager::selectSymbolGroups() {
    // Only groups that were actually drawn can bridge an unfinished replacement.
    using BoundsByLayer = std::unordered_map<std::string, std::vector<RectCoord>>;
    BoundsByLayer pending;
    BoundsByLayer fallbacks;
    const auto overlaps = [](const BoundsByLayer &bounds, const std::string &layer, const RectCoord &area) {
        const auto it = bounds.find(layer);
        return it != bounds.end() && std::any_of(it->second.begin(), it->second.end(), [&](const RectCoord &other) {
            return coordsutil::checkRectCoordHasArea2d(coordsutil::intersectRectCoords2d(area, other));
        });
    };

    for (const auto &[tile, state] : requestedTileStates) {
        if (state == TileState::CACHED) continue;
        for (const auto &[layer, groups] : tileSymbolGroupMap.at(tile).layers) {
            if (!std::get<0>(groups).graphicsReady || state == TileState::IN_SETUP) {
                pending[layer].push_back(tile.tileInfo.bounds);
            }
        }
    }
    for (const auto &[tile, symbols] : tileSymbolGroupMap) {
        const auto state = requestedTileStates.find(tile);
        if (state != requestedTileStates.end() && state->second == TileState::VISIBLE) continue;
        for (const auto &[layer, groups] : symbols.layers) {
            if (std::get<0>(groups).displayed && overlaps(pending, layer, tile.tileInfo.bounds)) {
                fallbacks[layer].push_back(tile.tileInfo.bounds);
            }
        }
    }

    for (auto &[tile, symbols] : tileSymbolGroupMap) {
        const auto state = requestedTileStates.find(tile);
        const bool visible = state != requestedTileStates.end() && state->second == TileState::VISIBLE;
        for (auto &[layer, groups] : symbols.layers) {
            auto &[readiness, objects] = groups;
            if (!readiness.graphicsReady) continue;
            const bool display = visible
                ? readiness.displayed || !overlaps(fallbacks, layer, tile.tileInfo.bounds)
                : readiness.displayed && overlaps(pending, layer, tile.tileInfo.bounds);
            readiness.selected = display;
            if (display == readiness.displayed) continue;
            readiness.needsPlacementUpload = display;
            for (const auto &group : objects) {
                group.syncAccess([display](const auto &group) {
                    if (display) group->removeFromCache();
                    else group->placedInCache();
                });
            }
        }
    }
    symbolTilesDirty = false;
}

void Tiled2dMapVectorSourceSymbolDataManager::publishSymbolTileHandoff() {
    if (!symbolHandoffPending) return;
    for (const auto &[tile, symbols] : tileSymbolGroupMap) {
        for (const auto &[layer, groups] : symbols.layers) {
            if (std::get<0>(groups).needsPlacementUpload) return;
        }
    }
    for (auto &[tile, symbols] : tileSymbolGroupMap) {
        for (auto &[layer, groups] : symbols.layers) {
            auto &readiness = std::get<0>(groups);
            readiness.displayed = readiness.selected;
        }
    }
    symbolHandoffPending = false;

    // The outgoing graphics remain alive until their replacement passes are published.
    pregenerateRenderPasses();
    bool removedGroups = !tilesToClear.empty();
    for (auto it = tileSymbolGroupMap.begin(); it != tileSymbolGroupMap.end();) {
        const auto &[tile, symbols] = *it;
        if (requestedTileStates.contains(tile) || std::any_of(symbols.layers.begin(), symbols.layers.end(), [](const auto &entry) {
            return std::get<0>(entry.second).displayed;
        })) {
            ++it;
            continue;
        }
        for (const auto &[layer, groups] : symbols.layers) {
            if (!std::get<0>(groups).graphicsReady) continue;
            for (const auto &group : std::get<1>(groups)) tilesToClear.push_back(group);
        }
        removedGroups = true;
        appliedTerrainRevisions.erase(tile);
        it = tileSymbolGroupMap.erase(it);
    }
    for (const auto &group : tilesToClear) {
        group.syncAccess([](const auto &group) { group->clearGraphics(); });
    }
    tilesToClear.clear();
    if (removedGroups) animationCoordinatorMap->clearAnimationCoordinators();
}

void Tiled2dMapVectorSourceSymbolDataManager::setSprites(std::string spriteId, std::shared_ptr<SpriteData> spriteData, std::shared_ptr<TextureHolderInterface> spriteTexture) {
    sprites.emplace_back(spriteData, spriteTexture);

    if (!tileSymbolGroupMap.empty()) {
        // Call directly, this does not need graphics environment.
        setupExistingSymbolWithSprite(spriteData, spriteTexture);
    }
}

void Tiled2dMapVectorSourceSymbolDataManager::setupExistingSymbolWithSprite(std::shared_ptr<SpriteData> spriteData, std::shared_ptr<TextureHolderInterface> spriteTexture) {
    auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) {
        return;
    }

    for (const auto &[tile, symbols] : tileSymbolGroupMap) {
        for (const auto &[layerIdentifier, symbolGroups] : symbols.layers) {
            const auto &[readiness, groups] = symbolGroups;
            // A group may be waiting for a web font. Graphics setup delivers the saved sprites.
            if (!readiness.isInitialized()) continue;
            for (const auto &symbolGroup : groups) {
                symbolGroup.syncAccess([spriteData, spriteTexture](auto group) {
                    group->addSprite(spriteData, spriteTexture);
                });
            }
        }
    }
}

void Tiled2dMapVectorSourceSymbolDataManager::collisionDetection(std::vector<std::string> layerIdentifiers, std::shared_ptr<CollisionGrid> collisionGrid) {
    auto mapInterface = this->mapInterface.lock();
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    auto converter = mapInterface ? mapInterface->getCoordinateConverterHelper() : nullptr;
    if (!camera || !converter || !renderingContext) {
        return;
    }

    double zoom = camera->getZoom();



    double zoomIdentifier = layerConfig->getZoomIdentifier(zoom);
    double rotation = -camera->getRotation();
    auto scaleFactor = camera->getScalingFactor();

    std::vector<std::shared_ptr<Tiled2dMapVectorSymbolObject>> allObjects;

    // packed sort keys, reused across layers so the collision pass does not reallocate per frame
    struct SymbolSortKey {
        double sortKey;
        size_t tileIndex;
        size_t objectIndex;
    };
    std::vector<SymbolSortKey> sortKeys;
    std::vector<SymbolGroupReadiness *> uploadedGroups;
    std::vector<Actor<Tiled2dMapVectorSymbolGroup>> newlySelected;
    struct PlacementUpload {
        double rotation;
        Vec2I viewport;
        std::vector<float> vpMatrix;
        Vec3D origin;
        int64_t now;
    };
    std::optional<PlacementUpload> upload;
    const auto updateIncoming = [&](const auto &group) {
        if (!upload) {
            const auto camera3d = camera->asMapCamera3d();
            upload = PlacementUpload{
                camera3d && camera3d->isPoseCameraActive() ? 0.0 : camera->getRotation(),
                renderingContext->getViewportSize(), camera->asCameraInterface()->getVpMatrix(),
                camera->asCameraInterface()->getOrigin(), DateHelper::currentTimeMillis()};
        }
        group->update(zoomIdentifier, upload->rotation, scaleFactor, upload->now, upload->viewport, upload->vpMatrix, upload->origin);
    };

    for (const auto layerIdentifier: layerIdentifiers) {
        allObjects.clear();
        const auto retained = retainedSymbols.find(layerIdentifier);
        if (retained != retainedSymbols.end()) allObjects = retained->second;

        for (auto &[tile, symbols]: tileSymbolGroupMap) {
            const auto objectsIt = symbols.layers.find(layerIdentifier);
            if (objectsIt != symbols.layers.end() && std::get<0>(objectsIt->second).selected) {
                auto &[readiness, groups] = objectsIt->second;
                if (readiness.needsPlacementUpload) {
                    newlySelected.insert(newlySelected.end(), groups.begin(), groups.end());
                    uploadedGroups.push_back(&readiness);
                }
                for (auto &symbolGroup: groups) {
                    symbolGroup.syncAccess([&](const auto &group) {
                        // New groups need their layout and coordinate ownership before collision placement.
                        if (readiness.needsPlacementUpload) updateIncoming(group);
                        const auto &symbols = group->getSymbolObjectsForCollision();
                        // reserve for what is about to be appended on top of what is already there;
                        // reserving only the incoming group's size was a no-op after the first group
                        allObjects.reserve(allObjects.size() + symbols.size());
                        allObjects.insert(allObjects.end(), symbols.begin(), symbols.end());
                    });
                }
            }
        }

        // Sort a packed key array rather than the shared_ptr vector: the comparator dereferenced two
        // pointers per comparison, which is a cache miss per comparison across a few thousand symbols.
        // The range direction, comparator and stability are kept identical, so the resulting order is
        // unchanged -- only where the keys are read from differs.
        sortKeys.clear();
        sortKeys.reserve(allObjects.size());
        for (size_t i = 0; i < allObjects.size(); ++i) {
            sortKeys.push_back({allObjects[i]->symbolSortKey, allObjects[i]->symbolTileIndex, i});
        }

        std::stable_sort(sortKeys.rbegin(), sortKeys.rend(), [](const SymbolSortKey &a, const SymbolSortKey &b) {
            if (a.sortKey == b.sortKey) {
                return a.tileIndex < b.tileIndex;
            }
            return a.sortKey > b.sortKey;
        });

        for (const auto &key: sortKeys) {
            allObjects[key.objectIndex]->collisionDetection(zoomIdentifier, rotation, scaleFactor, collisionGrid);
        }
    }
    // Placement follows the regular buffer update. Apply its result to incoming groups before drawing this frame.
    for (const auto &group : newlySelected) group.syncAccess(updateIncoming);
    for (auto *readiness : uploadedGroups) readiness->needsPlacementUpload = false;
}

bool Tiled2dMapVectorSourceSymbolDataManager::update(int64_t now, bool updateTiles) {
    auto mapInterface = this->mapInterface.lock();
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    auto converter = mapInterface ? mapInterface->getCoordinateConverterHelper() : nullptr;
    if (!camera || !converter || !renderingContext) {
        return false;
    }

    bool animating = updateSymbolStates(now);
    updateTiles |= symbolStateRenderPassesDirty;
    double zoom = camera->getZoom();

    const auto viewPortSize = renderingContext->getViewportSize();
    const double zoomIdentifier = layerConfig->getZoomIdentifier(zoom);
    const auto camera3d = camera->asMapCamera3d();
    const double rotation = camera3d && camera3d->isPoseCameraActive() ? 0.0 : camera->getRotation();

    const auto scaleFactor = camera->getScalingFactor();
    const auto vpMatrix = camera->asCameraInterface()->getVpMatrix();
    const auto origin = camera->asCameraInterface()->getOrigin();

    bool anyRenderObjectsChanged = false;
    if (updateTiles) for (const auto &[tile, symbols]: tileSymbolGroupMap) {
        for (const auto &[layerIdentifier, symbolGroups]: symbols.layers) {
            const auto &readiness = std::get<0>(symbolGroups);
            if (!readiness.displayed || (symbolHandoffPending && !readiness.selected)) continue;
            for (auto &symbolGroup: std::get<1>(symbolGroups)) {
                bool renderObjectsChanged = symbolGroup.syncAccess([&zoomIdentifier, &rotation, &scaleFactor, &now, &viewPortSize, &vpMatrix, &origin](auto group){
                    return group->update(zoomIdentifier, rotation, scaleFactor, now, viewPortSize, vpMatrix, origin);
                });
                anyRenderObjectsChanged |= renderObjectsChanged;
            }
        }
    }

    if (anyRenderObjectsChanged || symbolStateRenderPassesDirty) {
        pregenerateRenderPasses();
    }

    if (animationCoordinatorMap->isAnimating()) {
        mapInterface->invalidate();
        animating = true;
    }

    return animating;
}

std::vector<std::shared_ptr<Tiled2dMapVectorSymbolObject>> Tiled2dMapVectorSourceSymbolDataManager::getSymbolsForState(
    const std::string &layerIdentifier, uint64_t featureIdentifier, bool visibleOnly,
    const std::optional<Tiled2dMapVersionedTileInfo> &requestedTile) {
    std::vector<std::shared_ptr<Tiled2dMapVectorSymbolObject>> result;
    for (const auto &[tile, symbols] : tileSymbolGroupMap) {
        if (requestedTile && !(tile == *requestedTile)) continue;
        const auto groups = symbols.layers.find(layerIdentifier);
        if (groups == symbols.layers.end()) continue;
        const auto &readiness = std::get<0>(groups->second);
        // Keep-alive lookups must not wait for a group that still holds its mailbox during initialization.
        if (!readiness.isInitialized() || (visibleOnly && !readiness.displayed)) continue;
        for (const auto &group : std::get<1>(groups->second)) {
            group.syncAccess([&](const auto &group) {
                if (visibleOnly && !group->isReady()) return;
                for (const auto &object : group->getSymbolObjectsForCollision()) {
                    if (object->featureContext->identifier == featureIdentifier) result.push_back(object);
                }
            });
        }
    }
    return result;
}

std::vector<std::pair<Tiled2dMapVersionedTileInfo, Tiled2dMapVectorTileInfo::FeatureTuple>>
Tiled2dMapVectorSourceSymbolDataManager::getStateFeatures(const SymbolVectorLayerDescription &style, std::optional<uint64_t> identifier) {
    std::vector<std::pair<Tiled2dMapVersionedTileInfo, Tiled2dMapVectorTileInfo::FeatureTuple>> result;
    for (const auto &[tile, symbols] : tileSymbolGroupMap) {
        const auto requested = requestedTileStates.find(tile);
        // A displayed fallback can outlive its source tile. Feature state must follow the
        // current source data so a reload can move or remove a retained symbol.
        if (requested == requestedTileStates.end() || requested->second != TileState::VISIBLE) continue;
        const auto layer = symbols.features->find(style.sourceLayer);
        if (layer == symbols.features->end()) continue;
        for (const auto &feature : *layer->second) {
            if (!identifier || std::get<0>(feature)->identifier == *identifier) result.emplace_back(tile, feature);
        }
    }
    return result;
}

void Tiled2dMapVectorSourceSymbolDataManager::pregenerateRenderPasses() {
    auto mapInterface = this->mapInterface.lock();
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!camera) {
        return ;
    }

    std::vector<std::shared_ptr<Tiled2dMapVectorLayer::TileRenderDescription>> renderDescriptions;

    for (const auto &[tile, symbols]: tileSymbolGroupMap) {
        for (const auto &[layerIdentifier, symbolGroups]: symbols.layers) {
            if (!std::get<0>(symbolGroups).displayed) continue;
            const int32_t index = layerNameIndexMap.at(layerIdentifier);
            bool selfMasked = selfMaskedLayers.find(index) != selfMaskedLayers.end();

            std::vector<std::shared_ptr< ::RenderObjectInterface>> renderObjects;
            for (const auto &group: std::get<1>(symbolGroups)) {
                group.syncAccess([&renderObjects](auto group){
                    auto groupRenderObjects = group->getRenderObjects();
                    renderObjects.insert(renderObjects.end(), std::make_move_iterator(groupRenderObjects.begin()), std::make_move_iterator(groupRenderObjects.end()));
                });
            }

            const auto &layerDescription = mapDescription->layers[index];
            const auto optRenderPassIndex = layerDescription->renderPassIndex;
            const int32_t renderPassIndex = optRenderPassIndex ? *optRenderPassIndex : 0;
            auto renderDescription = std::make_shared<Tiled2dMapVectorLayer::TileRenderDescription>(
                Tiled2dMapVectorLayer::TileRenderDescription{index, sourceHash, tile.tileInfo.zoomIdentifier, renderObjects,
                                                             nullptr, false, selfMasked, renderPassIndex,
                                                             layerDescription->renderPassStencilOptions, tile,
                                                             *layerDescription});
            renderDescription->isSymbol = true;
            renderDescriptions.push_back(std::move(renderDescription));
        }
    }


    for (const auto &state : symbolStates) {
        if (state->renderObjects.empty()) continue;
        const auto &style = *state->style;
        auto description = std::make_shared<Tiled2dMapVectorLayer::TileRenderDescription>(state->layerIndex, sourceHash,
            state->tile.tileInfo.zoomIdentifier, state->renderObjects, nullptr, false, style.selfMasked,
            style.renderPassIndex.value_or(0), style.renderPassStencilOptions, state->tile, style);
        description->isSymbol = true;
        renderDescriptions.push_back(std::move(description));
    }
    symbolStateRenderPassesDirty = false;

    vectorLayer.syncAccess([source = this->source, &renderDescriptions](const auto &layer){
        if(auto strong = layer.lock()) {
            strong->onRenderPassUpdate(source, true, renderDescriptions);
        }
    });

    mapInterface->invalidate();
}

bool Tiled2dMapVectorSourceSymbolDataManager::onClickUnconfirmed(const std::string &layer, const Vec2F &posScreen) {
    return false;
}

bool Tiled2dMapVectorSourceSymbolDataManager::onClickConfirmed(const std::string &layer, const Vec2F &posScreen) {
    auto lockSelfPtr = shared_from_this();

    if (!lockSelfPtr || (interactableLayers.find(layer) == interactableLayers.end() &&
                        retainedSymbolGroups.find(layer) == retainedSymbolGroups.end())) {
        return false;
    }

    auto mapInterface = lockSelfPtr->mapInterface.lock();
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    auto conversionHelper = mapInterface ? mapInterface->getCoordinateConverterHelper() : nullptr;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    auto strongSelectionDelegate = selectionDelegate.lock();
    if (!camera || !conversionHelper || !strongSelectionDelegate || !renderingContext) {
        return false;
    }

    double zoom = camera->getZoom();

    double rotation = camera->getRotation();
    auto viewportSize = renderingContext->getViewportSize();
    const std::vector<double> vpMatrix = *camera->getLastVpMatrixD();
    const bool is3d = mapInterface->is3d();
    Vec4D temp1 = Vec4D(0.0, 0.0, 0.0, 0.0);
    Vec4D temp2 = Vec4D(0.0, 0.0, 0.0, 0.0);
    const double halfWidth = viewportSize.x / 2.0;
    const double halfHeight = viewportSize.y / 2.0;
    const double sinNegGridAngle = lut::sin(rotation * M_PI / 180.0);
    const double cosNegGridAngle = lut::cos(rotation * M_PI / 180.0);
    auto const origin = camera->asCameraInterface()->getOrigin();
    // absolute camera position for the globe horizon test (getLastCameraPosition is origin-relative)
    const auto lastCameraPosition = camera->getLastCameraPosition();
    const Vec3D cameraPosition =
        lastCameraPosition
            ? Vec3D(lastCameraPosition->x + origin.x, lastCameraPosition->y + origin.y, lastCameraPosition->z + origin.z)
            : Vec3D(0.0, 0.0, 0.0);

    auto collisionEnvironment = CollisionUtil::CollisionEnvironment(vpMatrix, is3d, temp1, temp2, halfWidth, halfHeight, sinNegGridAngle, cosNegGridAngle, origin, cameraPosition);

    double zoomIdentifier = lockSelfPtr->layerConfig->getZoomIdentifier(zoom);

    double clickPadding = 16.0;
    CircleD clickHitCircleScreen(posScreen.x, viewportSize.y - posScreen.y, clickPadding);

    // The interaction manager already visits style layers in reverse draw order.
    // Include every drawn appearance: identical labels may still belong to the outgoing group.
    const auto retained = retainedSymbolGroups.find(layer);
    if (retained != retainedSymbolGroups.end()) {
        for (auto it = retained->second.rbegin(); it != retained->second.rend(); ++it) {
            const auto result = it->syncAccess([&](const auto &group) {
                return group->onClickConfirmed(clickHitCircleScreen, zoomIdentifier, collisionEnvironment);
            });
            if (result && strongSelectionDelegate->didSelectFeature(std::get<1>(*result), layer,
                conversionHelper->convert(CoordinateSystemIdentifiers::EPSG4326(), std::get<0>(*result)))) return true;
        }
    }

    for(const auto &[tile, symbols]: lockSelfPtr->tileSymbolGroupMap) {
        auto symbolGroups = symbols.layers.find(layer);
        if (symbolGroups != symbols.layers.end() && std::get<0>(symbolGroups->second).displayed) {
            for (const auto &symbolGroup: std::get<1>(symbolGroups->second)) {
                auto result = symbolGroup.syncAccess([&clickHitCircleScreen, zoomIdentifier, &collisionEnvironment](auto group) {
                    return group->onClickConfirmed(clickHitCircleScreen, zoomIdentifier, collisionEnvironment);
                });
                if (result) {
                    if (strongSelectionDelegate->didSelectFeature(std::get<1>(*result), layer, conversionHelper->convert(CoordinateSystemIdentifiers::EPSG4326(), std::get<0>(*result)))) {
                        return true;
                    }
                }
            }
        }

    }
    return false;
}

bool Tiled2dMapVectorSourceSymbolDataManager::performClick(const std::string &layer, const Coord &coord) {
    return false;
}

bool Tiled2dMapVectorSourceSymbolDataManager::onDoubleClick(const std::string &layer, const Vec2F &posScreen) {
    return false;
}

bool Tiled2dMapVectorSourceSymbolDataManager::onLongPress(const std::string &layer, const Vec2F &posScreen) {
    return false;
}

bool Tiled2dMapVectorSourceSymbolDataManager::onTwoFingerClick(const std::string &layer, const Vec2F &posScreen1, const Vec2F &posScreen2) {
    return false;
}

void Tiled2dMapVectorSourceSymbolDataManager::clearTouch() {

}

void Tiled2dMapVectorSourceSymbolDataManager::setSymbolDelegate(const /*not-null*/ std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> & symbolDelegate) {
    this->symbolDelegate = symbolDelegate;
}

void Tiled2dMapVectorSourceSymbolDataManager::enableAnimations(bool enabled) {
    animationsEnabled = enabled;
    animationCoordinatorMap->enableAnimations(enabled);
}
