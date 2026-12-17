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

#include "Actor.h"
#include "Coord.h"
#include "CoordinateConversionHelperInterface.h"
#include "CoordinateSystemIdentifiers.h"
#include "Future.hpp"
#include "LambdaTask.h"
#include "LoaderStatus.h"
#include "MapConfig.h"
#include "PolygonCoord.h"
#include "PrioritizedTiled2dMapTileInfo.h"
#include "QuadCoord.h"
#include "SchedulerInterface.h"
#include "TileState.h"
#include "Tiled2dMap3dTileDetailSelector.h"
#include "Tiled2dMap3dDistanceBasedTerrainSelector.h"
#include "Tiled2dMap3dTileSelection.h"
#include "Tiled2dMapLayerConfig.h"
#include "TavIndexInterface.h"
#include "Tiled2dMapSourceInterface.h"
#include "Tiled2dMapVersionedTileInfo.h"
#include "Tiled2dMapZoomInfo.h"
#include "Tiled2dMapZoomLevelInfo.h"
#include "Vec3D.h"
#include "Vec3F.h"
#include "gpc.h"
#include <atomic>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <stop_token>
#include "TiledSourceStatisticsState.h"

class Tiled2dMapElevationProvider;

// Move-only owning holder for a gpc_polygon.
// Calls gpc_free_polygon on destruction.
class GPCPolygonHolder {
  private:
    gpc_polygon poly;

  public:
    GPCPolygonHolder() noexcept
        : poly{} {}
    ~GPCPolygonHolder() { reset(); }
    GPCPolygonHolder(GPCPolygonHolder &&other) noexcept
        : poly{} {
        other.swap(*this);
    }
    GPCPolygonHolder &operator=(GPCPolygonHolder &&other) noexcept {
        other.swap(*this);
        return *this;
    }

    // No copy
    GPCPolygonHolder(GPCPolygonHolder const &) = delete;
    GPCPolygonHolder &operator=(GPCPolygonHolder const &) = delete;

    void swap(GPCPolygonHolder &other) noexcept { std::swap(poly, other.poly); }

    // Get gpc_polygon pointer for an _output_ parameter of a gpc_... call.
    // Frees currently owned polygon first.
    gpc_polygon *set() {
        reset();
        return &poly;
    }

    // Get gpc_polygon pointer for input parameter of a gpc_... call.
    gpc_polygon *get() { return &poly; }
    const gpc_polygon *get() const { return &poly; }

    operator bool() const {
        assert((poly.num_contours == 0) == (poly.contour == NULL));
        return poly.num_contours != 0;
    }

    void reset() {
        if (poly.num_contours) {
            gpc_free_polygon(&poly);
        }
        poly = {};
    }
};

// Axis aligned bounds, used only to skip gpc clips that provably cannot change the outcome.
// Disjoint bounds imply disjoint polygons, so a negative overlap test is always safe. Bounds that
// straddle the antimeridian simply produce an over-large box, which loses the shortcut rather than
// giving a wrong answer.
struct TileMaskBounds {
    bool valid = false;
    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;

    void add(double x, double y) {
        if (!valid) {
            minX = maxX = x;
            minY = maxY = y;
            valid = true;
            return;
        }
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
    }

    void add(const ::PolygonCoord &polygon) {
        for (const auto &position : polygon.positions) {
            add(position.x, position.y);
        }
    }

    void add(const std::vector<::PolygonCoord> &polygons) {
        for (const auto &polygon : polygons) {
            add(polygon);
        }
    }

    bool overlaps(const TileMaskBounds &other) const {
        return valid && other.valid && minX <= other.maxX && other.minX <= maxX && minY <= other.maxY &&
               other.minY <= maxY;
    }
};

template <class R> struct TileWrapper {
  public:
    const R result;
    std::vector<::PolygonCoord> masks;
    const PolygonCoord tileBounds;
    GPCPolygonHolder tilePolygon;
    TileState state = TileState::IN_SETUP;
    int tessellationFactor;
    double precisionMetric;

    TileWrapper(const R &result, const std::vector<::PolygonCoord> &masks, const PolygonCoord &tileBounds,
                GPCPolygonHolder &&tilePolygon, int tessellationFactor, double precisionMetric)
        : result(std::move(result))
        , masks(std::move(masks))
        , tileBounds(std::move(tileBounds))
        , tilePolygon(std::move(tilePolygon))
        , tessellationFactor(tessellationFactor)
        , precisionMetric(precisionMetric) {};
};

struct Tiled2dMapZoomLevelGeometry final {
    double tileWidthAdj;
    double tileHeightAdj;
    double boundsLeft;
    double boundsTop;
};

class Tiled2dMapSourceReadyInterface {
  public:
    virtual ~Tiled2dMapSourceReadyInterface() = default;

    virtual void setTileReady(const Tiled2dMapVersionedTileInfo &tile) = 0;
};

// L is the Loading type; std::shared_ptr to either DataLoaderResult or TextureLoaderResult (or compatible class).
// R is the Result type
//
// NOTE: only include the implementation header Tile2dMapSourceImpl.h
// selectively to avoid including this in too many compilation units.
// Instantiate the template with the chosen type parameters for the derived class,
// e.g. at the bottom of the .cpp of the derived class:
//
//  #include <Tiled2dMapSourceImpl.h>
//  template class Tiled2dMapSource<std::shared_ptr<FooLoaderResult>, FooResultType>;
template <class L, class R>
class Tiled2dMapSource : public Tiled2dMapSourceInterface,
                         public Tiled2dMapSourceReadyInterface,
                         public std::enable_shared_from_this<Tiled2dMapSourceInterface>,
                         public ActorObject {
  public:
    Tiled2dMapSource(const MapConfig &mapConfig, const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig,
                     const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                     const std::shared_ptr<SchedulerInterface> &scheduler, float screenDensityPpi, size_t loaderCount,
                     std::string layerName);
    ~Tiled2dMapSource() override {
        TiledSourceStatisticsState::remove(this);
        clearPoseTileCache();
    }

    virtual void onVisibleBoundsChanged(const ::RectCoord &visibleBounds, int curT, double zoom) override;

    virtual void onCameraChange(const std::vector<float> &viewMatrix, const std::vector<float> &projectionMatrix,
                                const ::Vec3D &origin, float verticalFov, float horizontalFov, float width, float height,
                                float focusPointAltitude, const ::Coord &focusPointPosition, float zoom,
                                const std::optional<::Vec3D> &cameraPosition, ::MapCamera3dMode cameraMode) override;

    virtual bool isTileVisible(const Tiled2dMapTileInfo &tileInfo);

    void setLayerAttached(bool attached) override;

    virtual void pause() override;

    virtual void resume() override;

    void setTileLoadingPaused(bool paused) override;

    void setMinZoomLevelIdentifier(std::optional<int32_t> value) override;

    void setMaxZoomLevelIdentifier(std::optional<int32_t> value) override;

    std::optional<int32_t> getMinZoomLevelIdentifier() override;

    std::optional<int32_t> getMaxZoomLevelIdentifier() override;

    void setZoomLevelScaleFactor(float value) override;

    virtual ::LayerReadyState isReadyToRenderOffscreen() override;

    virtual void setErrorManager(const std::shared_ptr<::ErrorManager> &errorManager) override;

    virtual void forceReload() override;

    virtual void reloadTiles();

    void setMaskTileGeometryTileSelectionOptimizationEnabled(bool enabled);

    /** Uses the conservative terrain-aware 3D selector for sources whose content is displaced by a DEM. */
    void setDisplacedTerrainTileSelectionEnabled(bool enabled);

    /** Loaded DEM tiles the terrain pose selection reads slopes and height ranges from. */
    void setTerrainElevationProvider(const std::shared_ptr<Tiled2dMapElevationProvider> &provider) {
        terrainElevationProvider = provider;
        lastCameraInputHash = -1;
    }

    // Lets a source answer "does this tile exist" before requesting it. See tileAvailabilityProvider.
    void setTileAvailabilityProvider(std::function<std::optional<bool>(const Tiled2dMapTileInfo &)> provider);

    // Tiled2dMapSourceInterface: the same thing driven by a TAV file rather than a lambda, for
    // layers built in code instead of from a style json.
    void setTileAvailability(const std::shared_ptr<::TavIndexInterface> &availability) override;

    void setTileReady(const Tiled2dMapVersionedTileInfo &tile) override;

    void setTilesReady(const std::vector<Tiled2dMapVersionedTileInfo> &tiles);
  
  private:
    // Messages:
    void didLoad(Tiled2dMapTileInfo tile, size_t loaderIndex, uint64_t requestId, bool expectingRefresh, std::optional<std::stop_token> postLoadStopToken, const R &result);
    void didLoadNoData(Tiled2dMapTileInfo tile, size_t loaderIndex, uint64_t requestId);
    void didFailPostLoading(Tiled2dMapTileInfo tile, size_t loaderIndex, uint64_t requestId, bool expectingRefresh, std::optional<std::stop_token> postLoadStopToken, std::string errorMsg);
    void didFailToLoad(Tiled2dMapTileInfo tile, size_t loaderIndex, uint64_t requestId, const LoaderStatus &status,
                       const std::optional<std::string> &errorCode);

    // Helper:
    void onAsyncLoad(Tiled2dMapTileInfo tile, size_t loaderIndex, uint64_t requestId, bool isRefresh, L res);

    void performDelayedTasks();

  protected:
    virtual void cancelLoad(Tiled2dMapTileInfo tile, size_t loaderIndex) = 0;

    virtual djinni::Future<L> loadDataAsync(Tiled2dMapTileInfo tile, size_t loaderIndex) = 0;
    virtual djinni::Future<L> getDataRefreshFuture(L loadedData) = 0;
    virtual bool isTileAvailableFromCache(Tiled2dMapTileInfo tile) const { return false; }

    virtual bool hasExpensivePostLoadingTask() = 0;

    // Stateful post-processing. If hasExpensivePostLoadingTask returned true, this will be executed outside actor access,
    // with a stoppable stopToken.
    virtual R postLoadingTask(L loadedData, Tiled2dMapTileInfo tile, uint64_t requestId, std::stop_token stopToken) = 0;

    // Call only while holding actor access; request IDs are unique across loaders.
    bool isCurrentLoadingRequest(const Tiled2dMapTileInfo &tile, uint64_t requestId) const {
        const auto loading = currentlyLoading.find(tile);
        return loading != currentlyLoading.end() && loading->second.requestId == requestId;
    }

    virtual bool usesFlatZoomScaleOnGlobe() const { return false; }
    float tileZoomScaleFactor() const {
        // OGC scale denominators assume a 0.28 mm pixel.
        const float densityFactor = zoomInfo.adaptScaleToScreen ? screenDensityPpi / (0.0254 / 0.00028) : 1.0;
        return zoomInfo.zoomLevelScaleFactor * densityFactor;
    }
    static double precisionMetricForZoomInterval(const Tiled2dMapZoomLevelInfo &previousLevel,
                                                 const Tiled2dMapZoomLevelInfo &currentLevel,
                                                 double startZoom, double endZoom, double normalizedZoom);
    static double precisionMetricFor2dZoomLevel(const std::vector<Tiled2dMapZoomLevelInfo> &levels,
                                                int levelIndex, double normalizedZoom);
    /** Source texels per screen pixel a terrain pose camera aims for in the nearest point of each tile. */
    // Slightly more than one texel per pixel in each direction keeps mipmapped imagery sharp
    // in the near field; this is the density 256 px style tiles reached before the tile size
    // was taken from the zoom level scale factor alone.
    virtual double get3dPoseTexelsPerPixel() const { return 1.3; }
    virtual bool shouldKeepSeedLevelIn3dPyramid() const { return !displacedTerrainTileSelectionEnabled; }
    virtual double get3dCullingElevationOffsetMin() const {
        return displacedTerrainTileSelectionEnabled ? -10000.0 : (poseCameraActive ? 0.0 : -500.0);
    }
    virtual double get3dCullingElevationOffsetMax() const { return displacedTerrainTileSelectionEnabled ? 10000.0 : 0.0; }
    virtual bool shouldRetainLoadedTileUntilReplacementReady() const { return displacedTerrainTileSelectionEnabled || poseCameraActive; }
    virtual bool shouldRetainTileAfterReplacementReady(const Tiled2dMapTileInfo &) const { return false; }
    virtual const Tiled2dMap3dTileDetailSelector &get3dTileDetailSelector() const {
        return (displacedTerrainTileSelectionEnabled || poseCameraActive)
                   ? static_cast<const Tiled2dMap3dTileDetailSelector &>(terrainDetailSelector)
                   : static_cast<const Tiled2dMap3dTileDetailSelector &>(tileDetailSelector);
    }
    virtual const Tiled2dMap3dTileSelection<Tiled2dMapSource<L, R>> &get3dTileSelection() const { return *tileSelection; }

    void update3dTileSelection();

    ::Vec3D transformToView(const ::Coord &position, const std::vector<float> &vpMatrix, const Vec3D &origin);
    ::Vec3D projectToScreen(const ::Vec3D &point, const std::vector<float> &vpMatrix);

    MapConfig mapConfig;
    std::shared_ptr<Tiled2dMapLayerConfig> layerConfig;
    int32_t layerSystemId;
    std::shared_ptr<CoordinateConversionHelperInterface> conversionHelper;
    std::weak_ptr<SchedulerInterface> scheduler;
    std::shared_ptr<::ErrorManager> errorManager;

    std::vector<Tiled2dMapZoomLevelInfo> zoomLevelInfos;
    std::vector<Tiled2dMapZoomLevelInfo> zoomLevelInfosWithVirtual;
    std::vector<Tiled2dMapZoomLevelGeometry> zoomLevelGeometryWithVirtual;
    Tiled2dMapZoomInfo zoomInfo;
    bool forceDrawPreviousLayers;
    bool cachedTilePromotionEnabled = false;
    bool maskTileGeometryTileSelectionOptimizationEnabled = false;
    int topMostZoomLevel;

    std::optional<int32_t> minZoomLevelIdentifier;
    std::optional<int32_t> maxZoomLevelIdentifier;

    std::map<Tiled2dMapTileInfo, TileWrapper<R>> currentTiles;
    std::map<Tiled2dMapTileInfo, TileWrapper<R>> outdatedTiles;

    int currentZoomLevelIdentifier = 0;

    int curT;
    double curZoom;

    std::unordered_set<Tiled2dMapTileInfo> currentVisibleTiles;

    // False until the first visible-bounds update has been processed; before
    // that, currentVisibleTiles is empty and must not count as ready-to-render.
    bool receivedVisibleBounds = false;
    std::unordered_set<Tiled2dMapTileInfo> retainedFallbackTiles;

    // Terrain pose: loaded tiles that left the selection stay here, not drawn, so a camera turning
    // back gets them without a new request. Least recently dropped tiles go first.
    struct PoseCachedTile {
        R result;
        typename std::list<Tiled2dMapTileInfo>::iterator order;
        size_t bytes;
    };
    std::unordered_map<Tiled2dMapTileInfo, PoseCachedTile> poseTileCache;
    std::list<Tiled2dMapTileInfo> poseTileCacheOrder; // most recently dropped first
    // Counted in TileCacheMemoryState::poseTileCacheBytes, whose total TileCacheMemoryState::poseTileCacheBudgetBytes
    // bounds; emptied by TileCacheMemory::trim and when the source leaves the pose camera.
    size_t poseTileCacheBytes = 0;
    uint64_t poseTileCacheTrimGeneration = 0;
    // Memory a cached result holds; sources that know their result size override the estimate.
    virtual size_t poseCacheBytes(const R &result) const { return 256 * 1024; }
    void applyPoseTileCacheTrim();
    bool usesPoseTileCache() const { return poseCameraActive && displacedTerrainTileSelectionEnabled; }
    void cachePoseTile(const Tiled2dMapTileInfo &tileInfo, const R &result);
    bool restorePoseTile(const Tiled2dMapTileInfo &tileInfo);
    void clearPoseTileCache();
    // Evicts this source's oldest cached tiles while all pose caches together exceed the budget.
    void evictPoseTilesOverBudget();
    void dropOldestPoseTile();
    void insertLoadedTile(const Tiled2dMapTileInfo &tile, const R &result);

    std::vector<VisibleTilesLayer> currentPyramid;
    int currentKeepZoomLevelOffset;
    std::vector<std::deque<Tiled2dMapTileInfo>> loadingQueues;
    std::unique_ptr<Tiled2dMap3dTileSelection<Tiled2dMapSource<L, R>>> tileSelection;
    Tiled2dMap3dScreenSpaceEdgeLengthSelector tileDetailSelector;
    Tiled2dMap3dDistanceBasedTerrainSelector terrainDetailSelector;
    bool displacedTerrainTileSelectionEnabled = false;
    std::shared_ptr<Tiled2dMapElevationProvider> terrainElevationProvider;
    bool poseCameraActive = false;
    // Reports the current tile set while TiledSourceStatisticsState is enabled.
    void publishTileStatistics();
    bool statisticsRepublisherRegistered = false;

    // Terrain pose surround refinement: once every selected tile is loaded and nothing is loading,
    // the coarse turning surround gets one level finer per idle round (see
    // DisplacedTerrainTiled2dMap3dTileSelection), until a camera move resets it.
    int poseSurroundRefinement = 0;
    std::optional<::Vec3D> poseSurroundRefinementEye;
    struct CameraInput {
        std::vector<float> viewMatrix;
        std::vector<float> projectionMatrix;
        ::Vec3D origin;
        float verticalFov;
        float horizontalFov;
        float width;
        float height;
        float focusPointAltitude;
        ::Coord focusPointPosition;
        float zoom;
        std::optional<::Vec3D> cameraPosition;
        ::MapCamera3dMode cameraMode;
    };
    std::optional<CameraInput> lastCameraInput;
    bool poseSurroundRefinementScheduled = false;
    void scheduleSurroundRefinementIfIdle();
    void refineSurroundIfIdle();
    size_t maxConcurrentTileLoads = 24;

    std::optional<RectCoord> currentViewBoundsRect = std::nullopt;

    bool isLayerAttached = true;
    std::atomic<bool> isPaused;
    // Debug pause, kept separate from the lifecycle isPaused so backgrounding/foregrounding the layer
    // does not cancel it (and vice versa). Tile selection runs only when both flags are cleared.
    std::atomic<bool> isTileLoadingPaused = false;

    float screenDensityPpi;
    std::set<Tiled2dMapTileInfo> readyTiles;

    size_t lastVisibleTilesHash = -1;

    // Hash of the camera inputs to onCameraChange. When unchanged the visible tile set cannot change,
    // so the whole selection walk is skipped.
    size_t lastCameraInputHash = -1;

    // DEM revision the last terrain pose selection used; empty when the selection does not depend on
    // the DEM. Newly loaded DEM tiles change the selection, so offscreen rendering waits for it.
    std::optional<uint64_t> selectedTerrainRevision;

    virtual void onVisibleTilesChanged(const std::vector<VisibleTilesLayer> &pyramid, bool keepMultipleLevels,
                                       int keepZoomLevelOffset = 0);

  protected:
    bool shouldRetainTileUntilReplacementReady(const Tiled2dMapTileInfo &tileInfo,
                                               const std::vector<VisibleTilesLayer> &pyramid) const;
    void initializeZoomLevelGeometryWithVirtual();
    void pruneRetainedFallbackTiles();
    void scheduleFixedNumberOfLoadingTasks();
    void performLoadingTask(Tiled2dMapTileInfo tile, size_t loaderIndex);

    void updateTileMasks();
    virtual void updateZoomLevelFades();
    // Tiles that load or become ready one by one change the masks of many others. They mark the
    // masks stale and a single message, queued behind the tiles already waiting in the mailbox,
    // recomputes them once for all of them.
    void scheduleTileMasksUpdate();
    void applyScheduledTileMasksUpdate();
    bool tileMasksUpdateScheduled = false;

    struct LoadingInfo {
        size_t loaderIndex;
        uint64_t requestId;
        // Interrupts a postLoadingTask (if hasExpensivePostLoadingTask)
        std::optional<std::stop_source> stopPostLoadingTask;
        bool refreshDoneWithoutData = false;
        
        ~LoadingInfo() {
            requestStopPostLoadingTask();
        }

        void requestStopPostLoadingTask() {
            if (stopPostLoadingTask) {
                stopPostLoadingTask->request_stop();
            }
            stopPostLoadingTask.reset();
        }
    };
    std::unordered_map<Tiled2dMapTileInfo, LoadingInfo> currentlyLoading;
    uint64_t nextLoadRequestId = 0;

    const int64_t MAX_WAIT_TIME = 32000;
    const int64_t MIN_WAIT_TIME = 1000;

    struct ErrorInfo {
        int64_t lastLoad;
        int64_t delay;
    };

    std::unordered_map<size_t, std::map<Tiled2dMapTileInfo, ErrorInfo>> errorTiles;
    std::optional<int64_t> nextDelayTaskExecution;

    std::unordered_set<Tiled2dMapTileInfo> notFoundTiles;
    
    bool hasTileLoadingError(const Tiled2dMapTileInfo &tile) const;

    // Optional up-front answer to "does this tile exist", so absent tiles need not be discovered by
    // requesting them first. nullopt means not known - the tile is then requested as usual and
    // learned reactively. Set for sources that can answer this up front, from a declaration in the
    // style or from an index the source carries.
    std::function<std::optional<bool>(const Tiled2dMapTileInfo &)> tileAvailabilityProvider;

    // True when the tile is known not to exist, from either source of knowledge.
    bool isTileKnownUnavailable(const Tiled2dMapTileInfo &tile) const;
    // For each area where the target level has no tile, the deepest level that still covers it.
    // Without this the only coarser level actually loaded is the "always keep" one, many zoom
    // levels above the target.
    std::unordered_set<Tiled2dMapTileInfo> computeAvailabilityPromotions(const std::vector<VisibleTilesLayer> &pyramid) const;

    std::string layerName;

    // Screen footprint in layer coordinates; tiles outside it are not drawn.
    std::vector<PolygonCoord> currentViewBounds = {};

  private:

    template <class Source> friend class DefaultTiled2dMap3dTileSelection;
    template <class Source> friend class DisplacedTerrainTiled2dMap3dTileSelection;
};
