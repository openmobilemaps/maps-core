#pragma once

#include "TerrainHeightField.h"
#include "MapInterface.h"
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class MapInterface;
class MapCameraInterface;

// Internal map-level owner of the one field bound by RenderingContextInterface. A source is
// registered by its layer, but the field and its render passes belong to the map.
class MapTerrain : public std::enable_shared_from_this<MapTerrain> {
public:
    enum class SourceKind { displacedRaster, vectorStyle, explicitSource };
    using ReferenceCallback = std::function<void()>;
    using TilesCallback = std::function<void(const VectorSet<Tiled2dMapRasterTileInfo> &)>;

    explicit MapTerrain(std::weak_ptr<MapInterface> map) : map(std::move(map)) {}
    void setSource(const void *owner, SourceKind kind, int32_t layerIndex,
                   const std::shared_ptr<Tiled2dMapElevationProvider> &provider, int32_t coordinateSystem,
                   std::vector<int32_t> layerOrder = {});
    void removeSource(const void *owner);
    void onTilesUpdated(const void *owner, const VectorSet<Tiled2dMapRasterTileInfo> &tiles);
    // DEM tiles of a source that are selected but still loading, see TerrainHeightField::setLoadingTiles.
    void onLoadingTilesUpdated(const void *owner, const std::vector<::RectCoord> &bounds);
    void addConsumer(const void *owner, ReferenceCallback referenceChanged, TilesCallback tilesChanged);
    void removeConsumer(const void *owner);
    std::shared_ptr<TerrainHeightField> heightField() const;
    std::shared_ptr<Tiled2dMapElevationProvider> elevationProvider() const;
    VectorSet<Tiled2dMapRasterTileInfo> currentTiles() const;
    bool hasPendingSource() const;
    void onCameraChanged(const std::shared_ptr<MapCameraInterface> &oldCamera,
                         const std::shared_ptr<MapCameraInterface> &newCamera);
    std::vector<std::shared_ptr<RenderPassInterface>> buildRenderPasses();
    void clear();

private:
    void applySource(const void *owner, SourceKind kind, int32_t layerIndex,
                     const std::shared_ptr<Tiled2dMapElevationProvider> &provider, int32_t coordinateSystem,
                     std::vector<int32_t> layerOrder, uint64_t generation);
    void notifyCurrentTiles();
    struct Source {
        const void *owner;
        SourceKind kind;
        int32_t layerIndex;
        std::vector<int32_t> layerOrder;
        uint64_t sequence;
        std::shared_ptr<Tiled2dMapElevationProvider> provider;
        int32_t coordinateSystem;
        VectorSet<Tiled2dMapRasterTileInfo> tiles;
        std::vector<::RectCoord> loadingTiles;
    };
    struct Consumer {
        const void *owner;
        ReferenceCallback referenceChanged;
        TilesCallback tilesChanged;
    };
    bool selectSource(); // mutex held; registration/selection runs on graphics thread
    void notifyReferences();
    void notifyTiles(const VectorSet<Tiled2dMapRasterTileInfo> &tiles);

    std::weak_ptr<MapInterface> map;
    mutable std::mutex mutex;
    std::vector<Source> sources;
    std::vector<Consumer> consumers;
    std::unordered_set<const void *> pendingRegistrations;
    std::unordered_map<const void *, VectorSet<Tiled2dMapRasterTileInfo>> pendingSourceTiles;
    std::unordered_map<const void *, uint64_t> sourceGenerations;
    const void *selectedOwner = nullptr;
    std::shared_ptr<Tiled2dMapElevationProvider> selectedProvider;
    std::shared_ptr<TerrainHeightField> field;
    uint64_t nextSequence = 0;
    bool destroyed = false;
};

// Kept outside the generated MapInterface API. ScopedMapInterface forwards this access through
// nested layer groups to the owning MapScene.
class MapTerrainAccess {
public:
    virtual ~MapTerrainAccess() = default;
    virtual std::shared_ptr<MapTerrain> getMapTerrain() = 0;
    virtual std::vector<int32_t> terrainLayerOrderFor(int32_t index) = 0;
};

inline std::shared_ptr<MapTerrain> terrainForMap(const std::shared_ptr<MapInterface> &map) {
    auto access = std::dynamic_pointer_cast<MapTerrainAccess>(map);
    return access ? access->getMapTerrain() : nullptr;
}

inline std::vector<int32_t> terrainLayerOrderForMap(const std::shared_ptr<MapInterface> &map, int32_t index) {
    auto access = std::dynamic_pointer_cast<MapTerrainAccess>(map);
    return access ? access->terrainLayerOrderFor(index) : std::vector<int32_t>{index};
}
