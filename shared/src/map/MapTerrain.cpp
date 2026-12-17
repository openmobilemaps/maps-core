#include "MapTerrain.h"
#include "MapCamera3d.h"
#include "LambdaTask.h"
#include "SchedulerInterface.h"
#include <algorithm>

void MapTerrain::setSource(const void *owner, SourceKind kind, int32_t layerIndex,
                           const std::shared_ptr<Tiled2dMapElevationProvider> &provider, int32_t coordinateSystem,
                           std::vector<int32_t> layerOrder) {
    uint64_t generation;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (destroyed) return;
        generation = ++sourceGenerations[owner];
        pendingRegistrations.insert(owner);
        if (!provider) pendingSourceTiles.erase(owner);
    }
    if (auto ownerMap = map.lock()) {
        if (auto scheduler = ownerMap->getScheduler()) {
            auto weakSelf = weak_from_this();
            scheduler->addTask(std::make_shared<LambdaTask>(
                TaskConfig("MapTerrain_setSource", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                [weakSelf, owner, kind, layerIndex, provider, coordinateSystem, layerOrder = std::move(layerOrder), generation]() mutable {
                    if (auto self = weakSelf.lock()) {
                        self->applySource(owner, kind, layerIndex, provider, coordinateSystem, std::move(layerOrder), generation);
                    }
                }));
            return;
        }
    }
    applySource(owner, kind, layerIndex, provider, coordinateSystem, std::move(layerOrder), generation);
}

void MapTerrain::applySource(const void *owner, SourceKind kind, int32_t layerIndex,
                             const std::shared_ptr<Tiled2dMapElevationProvider> &provider, int32_t coordinateSystem,
                             std::vector<int32_t> layerOrder, uint64_t generation) {
    if (layerOrder.empty()) layerOrder.push_back(layerIndex);
    bool changed = false;
    bool selectedTilesUpdated = false;
    std::shared_ptr<TerrainHeightField> updatedField;
    VectorSet<Tiled2dMapRasterTileInfo> selectedTiles;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (destroyed) return;
        if (sourceGenerations[owner] != generation) return;
        auto it = std::find_if(sources.begin(), sources.end(), [owner](const Source &s) { return s.owner == owner; });
        if (it == sources.end()) {
            if (provider) {
                auto pending = pendingSourceTiles.find(owner);
                auto tiles = pending == pendingSourceTiles.end() ? VectorSet<Tiled2dMapRasterTileInfo>{} : std::move(pending->second);
                sources.push_back({owner, kind, layerIndex, std::move(layerOrder), ++nextSequence, provider, coordinateSystem, std::move(tiles)});
            }
        } else if (provider) {
            // A style reload replaces the provider and invalidates that source's old DEM tiles.
            const auto pending = pendingSourceTiles.find(owner);
            if (pending != pendingSourceTiles.end()) {
                it->tiles = std::move(pending->second);
                selectedTilesUpdated = true;
            } else if (it->provider != provider) {
                it->tiles = {};
            }
            it->kind = kind;
            it->layerIndex = layerIndex;
            it->layerOrder = std::move(layerOrder);
            it->provider = provider;
            it->coordinateSystem = coordinateSystem;
        } else {
            sources.erase(it);
        }
        pendingRegistrations.erase(owner);
        pendingSourceTiles.erase(owner);
        changed = selectSource();
        if (changed) {
            const auto selected = std::find_if(sources.begin(), sources.end(), [this](const Source &s) { return s.owner == selectedOwner; });
            if (selected != sources.end()) selectedTiles = selected->tiles.copy();
        } else if (selectedTilesUpdated && selectedOwner == owner) {
            updatedField = field;
            selectedTiles = std::find_if(sources.begin(), sources.end(), [owner](const Source &s) { return s.owner == owner; })->tiles.copy();
        }
    }
    if (changed) {
        notifyReferences();
        notifyTiles(selectedTiles);
    } else if (updatedField) {
        updatedField->onTilesUpdated(selectedTiles);
        notifyTiles(selectedTiles);
    }
}

void MapTerrain::removeSource(const void *owner) { setSource(owner, SourceKind::displacedRaster, 0, nullptr, 0); }

bool MapTerrain::selectSource() {
    const Source *best = nullptr;
    for (const auto &candidate : sources) {
        if (!best || candidate.kind > best->kind ||
            (candidate.kind == best->kind && candidate.layerOrder > best->layerOrder) ||
            (candidate.kind == best->kind && candidate.layerOrder == best->layerOrder && candidate.sequence > best->sequence)) {
            best = &candidate;
        }
    }
    if (selectedOwner == (best ? best->owner : nullptr) &&
        selectedProvider == (best ? best->provider : nullptr)) return false;
    if (field) {
        field->setReferenceChangedCallback({});
        field->clear();
    }
    if (auto ownerMap = map.lock()) {
        if (auto camera = std::dynamic_pointer_cast<MapCamera3d>(ownerMap->getCamera())) {
            if (selectedProvider) camera->clearTerrainElevationProvider(selectedProvider);
            if (best) camera->setTerrainElevationProvider(best->provider);
            camera->setDepthRenderingRequired(this, best != nullptr);
        }
    }
    selectedOwner = best ? best->owner : nullptr;
    selectedProvider = best ? best->provider : nullptr;
    field = best ? std::make_shared<TerrainHeightField>(map, best->provider, best->coordinateSystem,
                                                        TerrainHeightField::sizeFromEnvironment()) : nullptr;
    if (field) {
        field->setReferenceChangedCallback([this] { notifyReferences(); });
        field->setLoadingTiles(best->loadingTiles);
        field->onTilesUpdated(best->tiles);
    }
    return true;
}

void MapTerrain::onTilesUpdated(const void *owner, const VectorSet<Tiled2dMapRasterTileInfo> &tiles) {
    std::shared_ptr<TerrainHeightField> current;
    bool selected = false;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (destroyed) return;
        if (pendingRegistrations.count(owner)) {
            pendingSourceTiles[owner] = tiles.copy();
            return;
        }
        auto it = std::find_if(sources.begin(), sources.end(), [owner](const Source &s) { return s.owner == owner; });
        if (it == sources.end()) {
            return;
        }
        it->tiles = tiles.copy();
        selected = selectedOwner == owner;
        if (selected) current = field;
    }
    if (current) current->onTilesUpdated(tiles);
    if (selected) {
        if (auto ownerMap = map.lock()) {
            if (auto scheduler = ownerMap->getScheduler()) {
                auto weakSelf = weak_from_this();
                scheduler->addTask(std::make_shared<LambdaTask>(
                    TaskConfig("MapTerrain_notifyTiles", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                    [weakSelf] { if (auto self = weakSelf.lock()) self->notifyCurrentTiles(); }));
                return;
            }
        }
        notifyTiles(tiles);
    }
}

void MapTerrain::onLoadingTilesUpdated(const void *owner, const std::vector<::RectCoord> &bounds) {
    std::shared_ptr<TerrainHeightField> current;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (destroyed) return;
        auto it = std::find_if(sources.begin(), sources.end(), [owner](const Source &s) { return s.owner == owner; });
        if (it == sources.end()) return;
        it->loadingTiles = bounds;
        if (selectedOwner == owner) current = field;
    }
    if (current) current->setLoadingTiles(bounds);
}

void MapTerrain::notifyCurrentTiles() {
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (destroyed) return;
        const auto it = std::find_if(sources.begin(), sources.end(), [this](const Source &s) { return s.owner == selectedOwner; });
        if (it != sources.end()) tiles = it->tiles.copy();
    }
    notifyTiles(tiles);
}

void MapTerrain::addConsumer(const void *owner, ReferenceCallback referenceChanged, TilesCallback tilesChanged) {
    VectorSet<Tiled2dMapRasterTileInfo> selectedTiles;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (destroyed) return;
        consumers.erase(std::remove_if(consumers.begin(), consumers.end(), [owner](const Consumer &c) { return c.owner == owner; }), consumers.end());
        consumers.push_back({owner, referenceChanged, tilesChanged});
        const auto source = std::find_if(sources.begin(), sources.end(), [this](const Source &s) { return s.owner == selectedOwner; });
        if (source != sources.end()) selectedTiles = source->tiles.copy();
    }
    // Late consumers must see the current source and its already loaded tiles immediately.
    if (referenceChanged) referenceChanged();
    if (tilesChanged) tilesChanged(selectedTiles);
}

void MapTerrain::removeConsumer(const void *owner) {
    std::lock_guard<std::mutex> lock(mutex);
    consumers.erase(std::remove_if(consumers.begin(), consumers.end(), [owner](const Consumer &c) { return c.owner == owner; }), consumers.end());
}

std::shared_ptr<TerrainHeightField> MapTerrain::heightField() const {
    std::lock_guard<std::mutex> lock(mutex);
    return field;
}

std::shared_ptr<Tiled2dMapElevationProvider> MapTerrain::elevationProvider() const {
    std::lock_guard<std::mutex> lock(mutex);
    return selectedProvider;
}

VectorSet<Tiled2dMapRasterTileInfo> MapTerrain::currentTiles() const {
    std::lock_guard<std::mutex> lock(mutex);
    const auto source = std::find_if(sources.begin(), sources.end(), [this](const Source &s) { return s.owner == selectedOwner; });
    return source == sources.end() ? VectorSet<Tiled2dMapRasterTileInfo>{} : source->tiles.copy();
}

bool MapTerrain::hasPendingSource() const {
    std::lock_guard<std::mutex> lock(mutex);
    return !pendingRegistrations.empty();
}

void MapTerrain::onCameraChanged(const std::shared_ptr<MapCameraInterface> &oldCamera,
                                 const std::shared_ptr<MapCameraInterface> &newCamera) {
    const auto provider = elevationProvider();
    if (!provider) return;
    if (auto old3d = std::dynamic_pointer_cast<MapCamera3d>(oldCamera)) old3d->clearTerrainElevationProvider(provider);
    if (auto old3d = std::dynamic_pointer_cast<MapCamera3d>(oldCamera)) old3d->setDepthRenderingRequired(this, false);
    if (auto new3d = std::dynamic_pointer_cast<MapCamera3d>(newCamera)) {
        new3d->setTerrainElevationProvider(provider);
        new3d->setDepthRenderingRequired(this, true);
    }
}

void MapTerrain::notifyReferences() {
    std::vector<ReferenceCallback> callbacks;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (destroyed) return;
        for (const auto &consumer : consumers) callbacks.push_back(consumer.referenceChanged);
    }
    for (const auto &callback : callbacks) if (callback) callback();
}

void MapTerrain::notifyTiles(const VectorSet<Tiled2dMapRasterTileInfo> &tiles) {
    std::vector<TilesCallback> callbacks;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (destroyed) return;
        for (const auto &consumer : consumers) callbacks.push_back(consumer.tilesChanged);
    }
    for (const auto &callback : callbacks) if (callback) callback(tiles);
}

std::vector<std::shared_ptr<RenderPassInterface>> MapTerrain::buildRenderPasses() {
    auto current = heightField();
    return current ? current->buildRenderPasses() : std::vector<std::shared_ptr<RenderPassInterface>>{};
}

void MapTerrain::clear() {
    std::lock_guard<std::mutex> lock(mutex);
    if (destroyed) return;
    destroyed = true;
    if (field) {
        field->setReferenceChangedCallback({});
        field->clear();
    }
    if (auto ownerMap = map.lock()) {
        if (auto camera = std::dynamic_pointer_cast<MapCamera3d>(ownerMap->getCamera())) {
            if (selectedProvider) camera->clearTerrainElevationProvider(selectedProvider);
            camera->setDepthRenderingRequired(this, false);
        }
    }
    field.reset();
    selectedProvider.reset();
    selectedOwner = nullptr;
    sources.clear();
    pendingRegistrations.clear();
    pendingSourceTiles.clear();
    sourceGenerations.clear();
    consumers.clear();
}
