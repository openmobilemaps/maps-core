#pragma once

#include "convert.hpp"
#include "tile.hpp"
#include "clip.hpp"

#include "GeoJsonTypes.h"
#include "GeoJsonParser.h"
#include "GeobufParser.h"
#include "Tiled2dMapVectorLayerLocalDataProviderInterface.h"

#include "CoordinateSystemIdentifiers.h"
#include "LoaderInterface.h"
#include "LoaderHelper.h"
#include "StringInterner.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

struct TileOptions {
    // simplification tolerance (higher means simpler)
    double tolerance = 1.0;

    // tile extent
    uint32_t extent = 4096;

    // tile buffer on each side
    uint32_t buffer = 64;
};

enum class GeoDataFormat { GeoJson, Geobuf };

struct Options : TileOptions {
    GeoDataFormat dataFormat = GeoDataFormat::GeoJson;

    // coordinate system used by the source GeoJSON
    int32_t sourceCoordinateSystemIdentifier = CoordinateSystemIdentifiers::EPSG4326();

    bool lineMetrics = false;

    // min zoom to will be visible
    uint8_t minZoom = 0;

    // max zoom to preserve detail on
    uint8_t maxZoom = 18;

    // max zoom in the tile index
    uint8_t indexMaxZoom = 5;

    // max number of points per tile in the tile index
    uint32_t indexMaxPoints = 100000;
};

inline uint64_t toID(uint8_t z, uint32_t x, uint32_t y) {
    return (((1ull << z) * y + x) * 32) + z;
}

class GeoJSONVT: public GeoJSONVTInterface, public std::enable_shared_from_this<GeoJSONVT> {
private:
    std::weak_ptr<StringInterner> stringTable;
    uint64_t loadGeneration = 0;

public:
    Options options;

    const Tile emptyTile = Tile();

    GeoJSONVT(const std::shared_ptr<GeoJson> &geoJson,
              const std::shared_ptr<StringInterner> &stringTable,
              const Options &options_ = Options())
        : options(options_)
        , loadingResult(DataLoaderResult(std::nullopt, std::nullopt, LoaderStatus::OK, std::nullopt, nullptr))
        , stringTable(stringTable) {
        initialize(geoJson);
    }

    GeoJSONVT(const std::string &sourceName, const std::string &geoJsonUrl,
              const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
              const std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> &localDataProvider,
              const std::shared_ptr<StringInterner> &stringTable,
              const Options &options_ = Options())
        : options(options_)
        , sourceName(sourceName)
        , geoJsonUrl(geoJsonUrl)
        , loaders(loaders)
        , localDataProvider(localDataProvider)
        , stringTable(stringTable) {}

    const std::string sourceName;
    const std::string geoJsonUrl;
    std::vector<std::shared_ptr<::LoaderInterface>> loaders;
    std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> localDataProvider;
    std::recursive_mutex mutex;
    std::optional<DataLoaderResult> loadingResult;
    std::vector<std::shared_ptr<::djinni::Promise<std::shared_ptr<DataLoaderResult>>>> waitingPromises;
    WeakActor<GeoJSONTileDelegate> delegate;

    void load(bool fromLocal = true) {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        const auto generation = loadGeneration;
        auto weakSelf = weak_from_this();

        std::shared_ptr<::djinni::Future<::DataLoaderResult>> jsonLoaderFuture = nullptr;
        if(localDataProvider && fromLocal) {
            jsonLoaderFuture = std::make_shared<::djinni::Future<::DataLoaderResult>>(localDataProvider->loadGeojson(sourceName, geoJsonUrl));
        } else {
            jsonLoaderFuture = std::make_shared<::djinni::Future<::DataLoaderResult>>(LoaderHelper::loadDataAsync(geoJsonUrl, std::nullopt, loaders));
        }

        jsonLoaderFuture->then([weakSelf, fromLocal, generation](auto resultFuture){

            auto self = weakSelf.lock();
            if (!self) return;
            std::lock_guard<std::recursive_mutex> lock(self->mutex);
            if (generation != self->loadGeneration) return;
            auto strongStringTable = self->stringTable.lock();
            if (!strongStringTable) return;
            auto result = resultFuture.get();

            if (result.status != LoaderStatus::OK) {
                LogError <<= "Unable to load geoJson";

                // if we fail to load from local provider we try to load from remote
                if (fromLocal) {
                    self->load(false);
                    return;
                }
                else {
                    std::lock_guard<std::recursive_mutex> lock(self->mutex);
                    self->loadingResult = DataLoaderResult(std::nullopt, std::nullopt, result.status, result.errorCode, nullptr);
                    self->delegate.message(MFN(&GeoJSONTileDelegate::failedToLoad));
                }
            } else {
                try {
                    if (!result.data) throw std::runtime_error("Missing source data");
                    const auto bytes = std::as_bytes(std::span{result.data->buf(), result.data->len()});
                    auto geoJson = self->options.dataFormat == GeoDataFormat::Geobuf
                        ? GeobufParser::getGeoJson(bytes, *strongStringTable)
                        : GeoJsonParser::getGeoJsonFromString(
                            std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size()), *strongStringTable);
                    if (geoJson) {
                        self->initialize(geoJson);
                        std::lock_guard<std::recursive_mutex> lock(self->mutex);
                        self->loadingResult = DataLoaderResult(std::nullopt, std::nullopt, result.status, result.errorCode, nullptr);

                        if (self->delegate) {
                            // avoid call to null-delegate
                            // setting the delegate will call didLoad, result won't be lost
                            self->delegate.message(MFN(&GeoJSONTileDelegate::didLoad), self->options.maxZoom);
                        }
                    }
                }
                catch (const std::exception &ex) {
                    std::lock_guard<std::recursive_mutex> lock(self->mutex);
                    self->loadingResult = DataLoaderResult(std::nullopt, std::nullopt, LoaderStatus::ERROR_OTHER, "parse error", nullptr);
                    LogError << "Unable to parse vector source: " <<= ex.what();
                    if (self->delegate) self->delegate.message(MFN(&GeoJSONTileDelegate::failedToLoad));
                }
            }
            self->loaders.clear();

            self->resolveAllWaitingPromises();
        });
    }

    void initialize(const std::shared_ptr<GeoJson> &geoJson) {
        const uint32_t z2 = 1u << options.maxZoom;

        convert(geoJson->geometries, (options.tolerance / options.extent) / z2, options.sourceCoordinateSystemIdentifier, options.lineMetrics);

        indexPointFeatures(*geoJson);
        splitTile(geoJson->geometries, 0, 0, 0);
    }

    void setDelegate(const WeakActor<GeoJSONTileDelegate> delegate) override {
        this->delegate = delegate;
        std::lock_guard<std::recursive_mutex> lock(mutex);
        if (loadingResult && delegate) {
            if (loadingResult->status == LoaderStatus::OK) delegate.message(MFN(&GeoJSONTileDelegate::didLoad), options.maxZoom);
            else delegate.message(MFN(&GeoJSONTileDelegate::failedToLoad));
        }
    }

    bool hasLineMetrics() const override { return options.lineMetrics; }

    uint8_t getMinZoom() override {
        return options.minZoom;
    }

    uint8_t getMaxZoom() override {
        return options.maxZoom;
    }

	void reload(const std::vector<std::shared_ptr<::LoaderInterface>> &loaders) override {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        auto self = shared_from_this();
        ++loadGeneration;
        self->loadingResult = std::nullopt;
        self->loaders = loaders;
        self->tiles.clear();
        self->pointFeatures.clear();
        self->pointIndex = std::vector<PointIndexEntry>{};
        load();
    }

    void reload(const std::shared_ptr<GeoJson> &geoJson) override {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        const uint32_t z2 = 1u << options.maxZoom;

        convert(geoJson->geometries, (options.tolerance / options.extent) / z2, options.sourceCoordinateSystemIdentifier, options.lineMetrics);

        tiles.clear();
        indexPointFeatures(*geoJson);
        splitTile(geoJson->geometries, 0, 0, 0);
        ++loadGeneration;
        loadingResult = DataLoaderResult(std::nullopt, std::nullopt, LoaderStatus::OK, std::nullopt, nullptr);
        resolveAllWaitingPromises();
        if (delegate) delegate.message(MFN(&GeoJSONTileDelegate::didLoad), options.maxZoom);
    }


    bool isLoaded() override {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        return loadingResult != std::nullopt && loadingResult->status == LoaderStatus::OK;
    }

    void waitIfNotLoaded(std::shared_ptr<::djinni::Promise<std::shared_ptr<DataLoaderResult>>> promise) override {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        if (loadingResult) {
            promise->setValue(std::make_shared<DataLoaderResult>(std::nullopt, std::nullopt, loadingResult->status, loadingResult->errorCode, nullptr));
        } else {
            waitingPromises.push_back(promise);
        }
    }

    const GeoJSONTileInterface& getTile(const uint8_t z, const uint32_t x_, const uint32_t y) override {
        if (z > options.maxZoom)
            throw std::runtime_error("Requested zoom higher than maxZoom: " + std::to_string(z));

        const uint32_t z2 = 1u << z;
        const uint32_t x = ((x_ % z2) + z2) % z2; // wrap tile x coordinate
        const uint64_t id = toID(z, x, y);

        auto it = tiles.find(id);
        if (it != tiles.end())
            return it->second.computeTile();

        it = findParent(z, x, y);

        if (it == tiles.end())
            throw std::runtime_error("Parent tile not found");

        // if we found a parent tile containing the original geometry, we can drill down from it
        const auto& parent = it->second;

        // drill down parent tile up to the requested one
        splitTile(parent.source_features, parent.z, parent.x, parent.y, z, x, y);

        it = tiles.find(id);
        if (it != tiles.end())
            return it->second.computeTile();

        it = findParent(z, x, y);
        if (it == tiles.end())
            throw std::runtime_error("Parent tile not found");

        return emptyTile;
    }


    std::vector<std::shared_ptr<GeoJsonGeometry>> getTileFeatures(uint8_t z, uint32_t x, uint32_t y) override {
        if (pointFeatures.empty()) return getTile(z, x, y).getFeatures();
        if (z > options.maxZoom)
            throw std::runtime_error("Requested zoom higher than maxZoom: " + std::to_string(z));
        const uint32_t z2 = 1u << z;
        x %= z2;
        const auto &root = tiles.at(toID(0, 0, 0));
        const double buffer = double(options.buffer) / options.extent;
        std::vector<std::shared_ptr<GeoJsonGeometry>> features;
        if (z == 0) {
            features = pointFeatures;
        } else {
            const double minX = (x - buffer) / z2, maxX = (x + 1 + buffer) / z2;
            const double minY = (y - buffer) / z2, maxY = (y + 1 + buffer) / z2;
            auto first = std::lower_bound(pointIndex.begin(), pointIndex.end(), minX,
                [](const PointIndexEntry &entry, double x) { return entry.maxXThroughHere < x; });
            std::vector<size_t> matches;
            for (auto it = first; it != pointIndex.end() && it->minX < maxX; ++it) {
                const auto &feature = pointFeatures[it->featureIndex];
                if (feature->bboxMax.x >= minX && feature->bboxMax.y >= minY && feature->bboxMin.y < maxY)
                    matches.push_back(it->featureIndex);
            }
            // Tile feature order affects drawing and symbol placement; retain source order.
            std::sort(matches.begin(), matches.end());
            features.reserve(matches.size());
            for (size_t index : matches) features.push_back(pointFeatures[index]);
            // MultiPoints can cross tile boundaries, so keep the existing buffered clipping.
            features = clip<0>(features, minX, maxX, root.bboxMin.x, root.bboxMax.x);
            features = clip<1>(features, minY, maxY, root.bboxMin.y, root.bboxMax.y);
        }
        InternalTile tile(features, z, x, y, options.extent,
                          z == options.maxZoom ? 0 : options.tolerance / (z2 * options.extent));
        tile.computeTile();
        return std::move(tile.tile.features);
    }

private:
    struct PointIndexEntry {
        double minX;
        double maxXThroughHere;
        size_t featureIndex;
    };
    std::vector<std::shared_ptr<GeoJsonGeometry>> pointFeatures;
    std::vector<PointIndexEntry> pointIndex;
    std::unordered_map<uint64_t, InternalTile> tiles;

    void indexPointFeatures(const GeoJson &geoJson) {
        pointFeatures = geoJson.hasOnlyPoints ? geoJson.geometries : std::vector<std::shared_ptr<GeoJsonGeometry>>{};
        std::vector<PointIndexEntry> index;
        index.reserve(pointFeatures.size());
        for (size_t i = 0; i < pointFeatures.size(); ++i)
            index.push_back({pointFeatures[i]->bboxMin.x, pointFeatures[i]->bboxMax.x, i});
        std::sort(index.begin(), index.end(),
            [](const auto &a, const auto &b) { return a.minX < b.minX; });
        // Prefix maxima keep MultiPoints that start west of a query but extend into it.
        double maxX = -std::numeric_limits<double>::infinity();
        for (auto &entry : index) {
            maxX = std::max(maxX, entry.maxXThroughHere);
            entry.maxXThroughHere = maxX;
        }
        pointIndex = std::move(index);
    }

    std::unordered_map<uint64_t, InternalTile>::iterator findParent(const uint8_t z, const uint32_t x, const uint32_t y) {
        uint8_t z0 = z;
        uint32_t x0 = x;
        uint32_t y0 = y;

        const auto end = tiles.end();
        auto parent = end;

        while ((parent == end) && (z0 != 0)) {
            z0--;
            x0 = x0 / 2;
            y0 = y0 / 2;
            parent = tiles.find(toID(z0, x0, y0));
        }

        return parent;
    }

    void splitTile(const std::vector<std::shared_ptr<GeoJsonGeometry>> &geometries,
                   const uint8_t z,
                   const uint32_t x,
                   const uint32_t y,
                   const uint8_t cz = 0,
                   const uint32_t cx = 0,
                   const uint32_t cy = 0) {
        
        const double z2 = 1u << z;
        const uint64_t id = toID(z, x, y);
        
        auto it = tiles.find(id);
        
        if (it == tiles.end()) {
            const double tolerance =
            (z == options.maxZoom ? 0 : options.tolerance / (z2 * options.extent));
            it = tiles.emplace(id, InternalTile{ geometries, z, x, y, options.extent, tolerance}).first;
        }
        
        auto& tile = it->second;
        
        if (geometries.empty()) {
            // We need to keep empty tiles, otherwise getTile will throw an error
            return;
        }

        //if it's the first-pass tiling
        if (cz == 0u) {
            // Owning point access selects directly from the root; keep its source for legacy drilldown.
            // High minZoom or large feeds must not eagerly allocate an index that rendering never uses.
            if (!pointFeatures.empty() || z == options.maxZoom || (z >= options.minZoom &&
                (z >= options.indexMaxZoom || tile.tile.num_points <= options.indexMaxPoints))) {
                tile.source_features = geometries;
                return;
            }
        } else { // drilldown to a specific tile;
            // stop tiling if we reached base zoom
            if (z == options.maxZoom)
                return;
            
            // stop tiling if it's our target tile zoom
            if (z == cz) {
                tile.source_features = geometries;
                return;
            }
            
            // stop tiling if it's not an ancestor of the target tile
            const double m = 1u << (cz - z);
            if (x != static_cast<uint32_t>(std::floor(cx / m)) ||
                y != static_cast<uint32_t>(std::floor(cy / m))) {
                tile.source_features = geometries;
                return;
            }
        }
        
        const double p = 0.5 * options.buffer / options.extent;
        const auto& min = tile.bboxMin;
        const auto& max = tile.bboxMax;
        
        const auto left = clip<0>(geometries, (x - p) / z2, (x + 0.5 + p) / z2, min.x, max.x);
        
        splitTile(clip<1>(left, (y - p) / z2, (y + 0.5 + p) / z2, min.y, max.y), z + 1, x * 2, y * 2, cz, cx, cy);
        splitTile(clip<1>(left, (y + 0.5 - p) / z2, (y + 1 + p) / z2, min.y, max.y), z + 1, x * 2, y * 2 + 1, cz, cx, cy);
        
        const auto right = clip<0>(geometries, (x + 0.5 - p) / z2, (x + 1 + p) / z2, min.x, max.x);
        
        splitTile(clip<1>(right, (y - p) / z2, (y + 0.5 + p) / z2, min.y, max.y), z + 1, x * 2 + 1, y * 2, cz, cx, cy);
        splitTile(clip<1>(right, (y + 0.5 - p) / z2, (y + 1 + p) / z2, min.y, max.y), z + 1, x * 2 + 1, y * 2 + 1, cz, cx, cy);
        
        // if we sliced further down, no need to keep source geometry
        tile.source_features.clear();

        if (z < options.minZoom) {
            // if z smaller than min zoom, no need to keep tile, but we keep it
            // otherwise some loading states are never resolved
        }
    }

    void resolveAllWaitingPromises() {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        for (const auto &promise: waitingPromises) {
            if (loadingResult) {
                promise->setValue(std::make_shared<DataLoaderResult>(std::nullopt, std::nullopt, loadingResult->status, loadingResult->errorCode, nullptr));
            }
            else {
                promise->setValue(std::make_shared<DataLoaderResult>(std::nullopt, std::nullopt, LoaderStatus::ERROR_OTHER, std::nullopt, nullptr));
            }
        }
        waitingPromises.clear();
    }
};
