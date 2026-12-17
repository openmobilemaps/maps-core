/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorLayerParserHelper.h"

#include "Logger.h"
#include "RenderPassStencilOptions.h"
#include "json.h"
#include "VectorMapSourceDescription.h"
#include "DataLoaderResult.h"
#include "Tiled2dMapVectorLayer.h"
#include "LineVectorLayerDescription.h"
#include "PolygonVectorLayerDescription.h"
#include "PolygonExtrusionVectorLayerDescription.h"
#include "CircleVectorLayerDescription.h"
#include "SymbolVectorLayerDescription.h"
#include "RasterVectorLayerDescription.h"
#include "RasterDemSourceDescription.h"
#include "BackgroundVectorLayerDescription.h"
#include "ColorUtil.h"
#include "Tiled2dMapVectorStyleParser.h"
#include "Tiled2dMapVectorLayerParserResult.h"
#include "LoaderHelper.h"
#include "GeoJsonParser.h"
#include "GeoJsonVTFactory.h"
#include "InternedString.h"
#include "TavIndex.h"
#include <limits>
#include <charconv>
#include <stdexcept>
#include <tuple>
#include <variant>

namespace {

InterpolatorFunction parseTransitionEasing(const nlohmann::json &transition, InterpolatorFunction fallback) {
    const auto easing = transition.value("easing", std::string());
    if (easing.empty()) return fallback;
    if (easing == "linear") return InterpolatorFunction::Linear;
    if (easing == "ease-in") return InterpolatorFunction::EaseIn;
    if (easing == "ease-out") return InterpolatorFunction::EaseOut;
    if (easing == "ease-in-out") return InterpolatorFunction::EaseInOut;
    if (easing == "ease-in-bounce") return InterpolatorFunction::EaseInBounce;
    if (easing == "ease-out-bounce") return InterpolatorFunction::EaseOutBounce;
    return fallback;
}

bool retryableLoadFailure(const DataLoaderResult &result) {
    int httpStatus = 0;
    if (result.errorCode) {
        const auto &code = *result.errorCode;
        const auto parsed = std::from_chars(code.data(), code.data() + code.size(), httpStatus);
        if (parsed.ec != std::errc() || parsed.ptr != code.data() + code.size()) httpStatus = 0;
    }
    if (httpStatus >= 400 && httpStatus < 600) {
        return httpStatus == 408 || httpStatus == 429 || httpStatus >= 500;
    }
    return result.status == LoaderStatus::ERROR_NETWORK || result.status == LoaderStatus::ERROR_TIMEOUT;
}

std::variant<std::string, Tiled2dMapVectorLayerParserResult>
loadJsonData(const std::string &url, const std::vector<std::shared_ptr<LoaderInterface>> &loaders) {
    try {
        const auto result = LoaderHelper::loadData(url, std::nullopt, loaders);
        if (result.status != LoaderStatus::OK) {
            return Tiled2dMapVectorLayerParserResult(nullptr, result.status, result.errorCode, std::nullopt, url,
                                                    retryableLoadFailure(result));
        }
        if (!result.data || result.data->len() == 0) {
            return Tiled2dMapVectorLayerParserResult(nullptr, LoaderStatus::ERROR_OTHER, "Empty JSON response",
                                                    std::nullopt, url);
        }
        return std::string(reinterpret_cast<const char *>(result.data->buf()), result.data->len());
    } catch (const std::exception &ex) {
        return Tiled2dMapVectorLayerParserResult(nullptr, LoaderStatus::ERROR_OTHER, ex.what(), std::nullopt, url);
    }
}

// A positive integer "tileSize". Style sources and TileJSON both ignore other values (null, strings,
// fractions, zero or negative), so the source keeps its default.
std::optional<int> parseTileSize(const nlohmann::json &json) {
    if (!json.contains("tileSize") || !json["tileSize"].is_number_integer()) return std::nullopt;
    const auto value = json["tileSize"].get<int64_t>();
    if (value <= 0 || value > std::numeric_limits<int>::max()) return std::nullopt;
    return static_cast<int>(value);
}

std::string firstTileUrl(const nlohmann::json &json) {
    if (!json.contains("tiles") || !json["tiles"].is_array() || json["tiles"].empty() ||
        !json["tiles"][0].is_string() || json["tiles"][0].get_ref<const std::string &>().empty()) {
        throw std::invalid_argument("Expected a nonempty tiles array containing a tile URL");
    }
    return json["tiles"][0].get<std::string>();
}

// Optional extension for sources whose max zoom varies by region:
//   "maxzoom": 13,
//   "availability": [ { "maxzoom": 17, "bounds": [...] } ]
// The source's own "maxzoom" is what exists everywhere; each entry extends that, and only that,
// inside its bounds. Entries that do not reach past the source's maxzoom are dropped as
// redundant. Bounds use the same [topLeftLon, topLeftLat, bottomRightLon, bottomRightLat] order
// as this parser's "bounds" key -- note this is not the TileJSON spec's
// [west, south, east, north].
std::vector<VectorMapSourceAvailability> parseAvailability(const nlohmann::json &sourceJson, int sourceMaxZoom) {
    std::vector<VectorMapSourceAvailability> availability;
    if (!sourceJson.contains("availability") || !sourceJson["availability"].is_array()) {
        return availability;
    }
    for (const auto &entry : sourceJson["availability"]) {
        if (!entry.contains("bounds") || !entry["bounds"].is_array() || !entry.contains("maxzoom")) {
            continue;
        }
        std::vector<double> entryBounds;
        for (const auto &el : entry["bounds"].items()) {
            entryBounds.push_back(el.value().get<double>());
        }
        if (entryBounds.size() != 4) {
            continue;
        }
        const int regionMaxZoom = entry["maxzoom"].get<int>();
        if (regionMaxZoom <= sourceMaxZoom) {
            // Says nothing the source's own maxzoom does not already say.
            continue;
        }
        const auto topLeft = Coord(CoordinateSystemIdentifiers::EPSG4326(), entryBounds[0], entryBounds[1], 0);
        const auto bottomRight = Coord(CoordinateSystemIdentifiers::EPSG4326(), entryBounds[2], entryBounds[3], 0);
        availability.emplace_back(regionMaxZoom, RectCoord(topLeft, bottomRight));
    }
    return availability;
}

// Loads the source's TAV availability file, when it names one. That file is exact per tile, so it
// takes precedence over the rectangle list where a source carries both. Failing to load it is not
// fatal - the source keeps working and absent tiles go back to being discovered by request - but it
// is worth a log, since the point of the file is to avoid exactly those wasted requests.
std::shared_ptr<TavIndex> loadAvailabilityIndex(const nlohmann::json &sourceJson,
                                                const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                                                const std::unordered_map<std::string, std::string> &sourceUrlParams) {
    if (!sourceJson.contains("availabilityUrl") || !sourceJson["availabilityUrl"].is_string()) {
        return nullptr;
    }
    const auto url = Tiled2dMapVectorLayerParserHelper::replaceUrlParams(sourceJson["availabilityUrl"].get<std::string>(),
                                                                         sourceUrlParams);
    const auto result = LoaderHelper::loadData(url, std::nullopt, loaders);
    if (result.status != LoaderStatus::OK || !result.data) {
        LogError << "Could not load the tile availability file " << url
                 <<= "; tile availability will be discovered by request instead";
        return nullptr;
    }
    auto index = TavIndex::parse(result.data->buf(), result.data->len());
    if (!index) {
        LogError << "Not a valid TAV tile availability file: " <<= url;
    }
    return index;
}

} // namespace


Tiled2dMapVectorLayerParserResult Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromUrl(const std::string &layerName,
                                                        const std::string &styleJsonUrl,
                                                        const std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> &localDataProvider,
                                                        const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                                                        const std::shared_ptr<StringInterner> &stringTable,
                                                        const std::unordered_map<std::string, std::string> & sourceUrlParams) {
    auto loaded = loadJsonData(styleJsonUrl, loaders);
    if (auto error = std::get_if<Tiled2dMapVectorLayerParserResult>(&loaded)) return *error;
    auto result = parseStyleJsonFromString(layerName, std::get<std::string>(loaded), localDataProvider, loaders,
                                          stringTable, sourceUrlParams);
    if (result.status != LoaderStatus::OK && !result.errorUrl) result.errorUrl = styleJsonUrl;
    return result;
};

std::string Tiled2dMapVectorLayerParserHelper::replaceUrlParams(const std::string & url, const std::unordered_map<std::string, std::string> & sourceUrlParams) {
    std::string replaced = url;
    for (const auto & param : sourceUrlParams) {
        size_t xIndex = replaced.find("{" + param.first + "}", 0);
        if (xIndex == std::string::npos) continue;;
        replaced = replaced.replace(xIndex, param.first.size() + 2, param.second);
    }
    return replaced;
}

Tiled2dMapVectorLayerParserResult Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString(const std::string &layerName,
                                                        const std::string &styleJsonString,
                                                        const std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> &localDataProvider,
                                                        const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                                                        const std::shared_ptr<StringInterner> &stringTable,
                                                        const std::unordered_map<std::string, std::string> & sourceUrlParams) {

    std::optional<std::string> errorUrl;
    std::string context;
    try {
    auto json = nlohmann::json::parse(styleJsonString, nullptr, true, true);
    if (!json.is_object() || !json.contains("sources") || !json["sources"].is_object() ||
        !json.contains("layers") || !json["layers"].is_array()) {
        throw std::invalid_argument("Expected a style object with sources object and layers array");
    }

    std::vector<std::shared_ptr<VectorLayerDescription>> layers;
    std::map<std::tuple<std::string, std::string, int, int>, std::string> rasterMaskIdentifiers;

    std::map<std::string, std::shared_ptr<RasterVectorMapSourceDescription>> rasterSourceMap;

    std::map<std::string, std::shared_ptr<RasterDemVectorMapSourceDescription>> rasterDemSourceMap;

    std::map<std::string, std::shared_ptr<GeoJSONVTInterface>> geojsonSources;

    std::map<std::string, nlohmann::json> tileJsons;
    for (auto&[key, val]: json["sources"].items()) {
        context = "Source '" + key + "': ";
        errorUrl = std::nullopt;
        if (!val.is_object() || !val.contains("type") || !val["type"].is_string()) {
            throw std::invalid_argument("Expected a source object with a string type");
        }
        const auto type = val["type"].get<std::string>();
        if (type == "raster") {
            std::string url;
            std::optional<int> tileJsonTileSize;

            bool adaptScaleToScreen = true;
            int32_t numDrawPreviousLayers = 0;
            bool maskTiles = true;
            double zoomLevelScaleFactor = 1.0;
            bool explicitZoomLevelScaleFactor = false;

            bool overzoom = val.contains("overzoom")  ? val["overzoom"].get<bool>() : true;
            bool underzoom = val.contains("underzoom")  ? val["underzoom"].get<bool>() : false;
            bool forceDrawPreviousLayers = val.contains("forceDrawPreviousLayers") ? val["forceDrawPreviousLayers"].get<bool>() : false;
            bool crossfadeDrawPreviousLayers = val.contains("crossfadeDrawPreviousLayers") ? val["crossfadeDrawPreviousLayers"].get<bool>() : false;

            std::optional<std::vector<int>> levels;
            int minZoom = std::numeric_limits<int>::max();
            int maxZoom = 0;
            if (val.contains("levels")) {
                levels = std::vector<int>();
                for (auto &el: val["levels"].items()) {
                    int level = el.value().get<int>();
                    levels->push_back(level);
                    minZoom = std::min(minZoom, level);
                    maxZoom = std::max(maxZoom, level);
                }
            }
            if (!levels.has_value()) {
                minZoom = val.value("minzoom", 0);
                maxZoom = val.value("maxzoom", 22);
            }
            std::optional<int32_t> coordinateReferenceSystem;
            if(val.contains("crs") && val["crs"].is_string()) {
                coordinateReferenceSystem = CoordinateSystemIdentifiers::fromCrsIdentifier(val["crs"].get<std::string>());
            } else if(val["metadata"].is_object() && val["metadata"].contains("crs") && val["metadata"]["crs"].is_string()) {
                coordinateReferenceSystem = CoordinateSystemIdentifiers::fromCrsIdentifier(val["metadata"]["crs"].get<std::string>());
            }
            
            std::optional<::RectCoord> bounds;

            if (val["tiles"].is_array()) {
                url = firstTileUrl(val);
                adaptScaleToScreen = val.value("adaptScaleToScreen", adaptScaleToScreen);
                numDrawPreviousLayers = val.value("numDrawPreviousLayers", numDrawPreviousLayers);
                maskTiles = val.value("maskTiles", maskTiles);
                zoomLevelScaleFactor = val.value("zoomLevelScaleFactor", zoomLevelScaleFactor);
                explicitZoomLevelScaleFactor = val.contains("zoomLevelScaleFactor");

                if (val.contains("bounds")) {
                    auto tmpBounds = std::vector<double>();
                    for (auto &el: val["bounds"].items()) {
                        tmpBounds.push_back(el.value().get<double>());
                    }
                    if (tmpBounds.size() == 4) {
                        const auto topLeft = Coord(CoordinateSystemIdentifiers::EPSG4326(), tmpBounds[0], tmpBounds[1], 0);
                        const auto bottomRight = Coord(CoordinateSystemIdentifiers::EPSG4326(), tmpBounds[2], tmpBounds[3], 0);
                        bounds = RectCoord(topLeft, bottomRight);
                    }
                }


            } else if (val["url"].is_string()) {
                errorUrl = replaceUrlParams(val["url"].get<std::string>(), sourceUrlParams);
                auto loaded = loadJsonData(*errorUrl, loaders);
                if (auto error = std::get_if<Tiled2dMapVectorLayerParserResult>(&loaded)) {
                    error->errorCode = context + error->errorCode.value_or("Failed to load TileJSON");
                    return *error;
                }
                auto json = nlohmann::json::parse(std::get<std::string>(loaded), nullptr, true, true);
                url = firstTileUrl(json);
                tileJsonTileSize = parseTileSize(json);

                if (json.contains("bounds")) {
                    auto tmpBounds = std::vector<double>();
                    for (auto &el: json["bounds"].items()) {
                        tmpBounds.push_back(el.value().get<double>());
                    }
                    if (tmpBounds.size() == 4) {
                        const auto topLeft = Coord(CoordinateSystemIdentifiers::EPSG4326(), tmpBounds[0], tmpBounds[1], 0);
                        const auto bottomRight = Coord(CoordinateSystemIdentifiers::EPSG4326(), tmpBounds[2], tmpBounds[3], 0);
                        bounds = RectCoord(topLeft, bottomRight);
                    }
                }


                minZoom = json.value("minzoom", 0);
                maxZoom = json.value("maxzoom", 22);
            }

            if (url.empty()) throw std::invalid_argument("Missing raster tiles or TileJSON URL");
            auto rasterSourceDescription = std::make_shared<RasterVectorMapSourceDescription>(
                key,
                url,
                minZoom,
                maxZoom,
                bounds,
                zoomLevelScaleFactor,
                adaptScaleToScreen,
                numDrawPreviousLayers,
                underzoom,
                overzoom,
                forceDrawPreviousLayers,
                crossfadeDrawPreviousLayers,
                levels,
                coordinateReferenceSystem,
                maskTiles
            );
            // A tileSize on the style source takes precedence over the referenced TileJSON.
            rasterSourceDescription->tileSize = parseTileSize(val).value_or(tileJsonTileSize.value_or(rasterSourceDescription->tileSize));
            // Only the inline tiles branch reads a source zoomLevelScaleFactor; otherwise the tile size scale applies.
            rasterSourceDescription->explicitZoomLevelScaleFactor = explicitZoomLevelScaleFactor;
            rasterSourceDescription->availability = parseAvailability(val, maxZoom);
            rasterSourceDescription->availabilityIndex = loadAvailabilityIndex(val, loaders, sourceUrlParams);
            rasterSourceMap[key] = rasterSourceDescription;

        } else if (type == "raster-dem") {
            std::string url;

            std::optional<std::vector<int>> levels;
            int minZoom = std::numeric_limits<int>::max();
            int maxZoom = 0;
            if (val.contains("levels")) {
                levels = std::vector<int>();
                for (auto &el: val["levels"].items()) {
                    int level = el.value().get<int>();
                    levels->push_back(level);
                    minZoom = std::min(minZoom, level);
                    maxZoom = std::max(maxZoom, level);
                }
            }
            if (!levels.has_value()) {
                minZoom = val.value("minzoom", 0);
                maxZoom = val.value("maxzoom", 22);
            }
            std::optional<int32_t> coordinateReferenceSystem;
            if(val.contains("crs") && val["crs"].is_string()) {
                coordinateReferenceSystem = CoordinateSystemIdentifiers::fromCrsIdentifier(val["crs"].get<std::string>());
            } else if(val["metadata"].is_object() && val["metadata"].contains("crs") && val["metadata"]["crs"].is_string()) {
                coordinateReferenceSystem = CoordinateSystemIdentifiers::fromCrsIdentifier(val["metadata"]["crs"].get<std::string>());
            }

            std::optional<::RectCoord> bounds;

            if (val["tiles"].is_array() && !val["tiles"].empty()) {
                url = firstTileUrl(val);

                if (val.contains("bounds")) {
                    auto tmpBounds = std::vector<double>();
                    for (auto &el: val["bounds"].items()) {
                        tmpBounds.push_back(el.value().get<double>());
                    }
                    if (tmpBounds.size() == 4) {
                        const auto topLeft = Coord(CoordinateSystemIdentifiers::EPSG4326(), tmpBounds[0], tmpBounds[1], 0);
                        const auto bottomRight = Coord(CoordinateSystemIdentifiers::EPSG4326(), tmpBounds[2], tmpBounds[3], 0);
                        bounds = RectCoord(topLeft, bottomRight);
                    }
                }
            } else if (val["url"].is_string()) {
                errorUrl = replaceUrlParams(val["url"].get<std::string>(), sourceUrlParams);
                auto loaded = loadJsonData(*errorUrl, loaders);
                if (auto error = std::get_if<Tiled2dMapVectorLayerParserResult>(&loaded)) {
                    error->errorCode = context + error->errorCode.value_or("Failed to load TileJSON");
                    return *error;
                }
                auto json = nlohmann::json::parse(std::get<std::string>(loaded), nullptr, true, true);
                url = firstTileUrl(json);

                if (json.contains("bounds")) {
                    auto tmpBounds = std::vector<double>();
                    for (auto &el: json["bounds"].items()) {
                        tmpBounds.push_back(el.value().get<double>());
                    }
                    if (tmpBounds.size() == 4) {
                        const auto topLeft = Coord(CoordinateSystemIdentifiers::EPSG4326(), tmpBounds[0], tmpBounds[1], 0);
                        const auto bottomRight = Coord(CoordinateSystemIdentifiers::EPSG4326(), tmpBounds[2], tmpBounds[3], 0);
                        bounds = RectCoord(topLeft, bottomRight);
                    }
                }

                minZoom = json.value("minzoom", 0);
                maxZoom = json.value("maxzoom", 22);
            }

            if (url.empty()) throw std::invalid_argument("Missing raster-dem tiles or TileJSON URL");
            const auto encodingValue = val.value("encoding", "mapbox");
            RasterDemEncoding encoding = RasterDemEncoding::MAPBOX;
            if (encodingValue == "terrarium") {
                encoding = RasterDemEncoding::TERRARIUM;
            } else if (encodingValue != "mapbox") {
                LogError <<= "unsupported raster-dem encoding " + encodingValue + " for source " + key + ", falling back to mapbox.";
            }

            // zoom-behavior extensions, allowing the dem source to be aligned with the
            // zoom selection of the layer rendering the displaced terrain
            std::optional<float> zoomLevelScaleFactor;
            if (val.contains("zoomLevelScaleFactor")) {
                zoomLevelScaleFactor = val["zoomLevelScaleFactor"].get<float>();
            }
            std::optional<bool> adaptScaleToScreen;
            if (val.contains("adaptScaleToScreen")) {
                adaptScaleToScreen = val["adaptScaleToScreen"].get<bool>();
            }
            std::optional<bool> underzoom;
            if (val.contains("underzoom")) {
                underzoom = val["underzoom"].get<bool>();
            }
            std::optional<bool> overzoom;
            if (val.contains("overzoom")) {
                overzoom = val["overzoom"].get<bool>();
            }

            auto rasterDemSourceDescription = std::make_shared<RasterDemVectorMapSourceDescription>(
                key,
                url,
                minZoom,
                maxZoom,
                bounds,
                zoomLevelScaleFactor,
                adaptScaleToScreen,
                std::nullopt,
                underzoom,
                overzoom,
                levels,
                coordinateReferenceSystem,
                encoding
            );
            rasterDemSourceDescription->availability = parseAvailability(val, maxZoom);
            rasterDemSourceDescription->availabilityIndex = loadAvailabilityIndex(val, loaders, sourceUrlParams);
            rasterDemSourceMap[key] = std::move(rasterDemSourceDescription);

        } else if (type == "vector" && val["url"].is_string()) {
            errorUrl = replaceUrlParams(val["url"].get<std::string>(), sourceUrlParams);
            auto loaded = loadJsonData(*errorUrl, loaders);
            if (auto error = std::get_if<Tiled2dMapVectorLayerParserResult>(&loaded)) {
                error->errorCode = context + error->errorCode.value_or("Failed to load TileJSON");
                return *error;
            }
            tileJsons[key] = nlohmann::json::parse(std::get<std::string>(loaded), nullptr, true, true);
            if (!tileJsons[key].is_object()) throw std::invalid_argument("Expected a TileJSON object");

            // Allow style JSON source options to override fetched tilejson defaults.
            for (auto it = val.begin(); it != val.end(); ++it) {
                if (it.key() == "url" || it.key() == "type") {
                    continue;
                }
                tileJsons[key][it.key()] = it.value();
            }

        } else if (type == "vector" && val["tiles"].is_array()) {
            tileJsons[key] = val;
        } else if (type == "vector") {
            throw std::invalid_argument("Missing vector tiles or TileJSON URL");
        } else if (type == "geojson" || type == "geobuf") {
            Options options;
            options.dataFormat = type == "geobuf" ? GeoDataFormat::Geobuf : GeoDataFormat::GeoJson;
            options.lineMetrics = val.value("lineMetrics", false);
            for (const auto &layer : json["layers"]) {
                if (layer.value("source", "") == key && layer.contains("paint") &&
                    layer["paint"].contains("line-trim-offset")) options.lineMetrics = true;
            }

            if (val.contains("crs") && val["crs"].is_string()) {
                options.sourceCoordinateSystemIdentifier = CoordinateSystemIdentifiers::fromCrsIdentifier(val["crs"].get<std::string>());
            }
            if (val["minzoom"].is_number_integer()) {
                options.minZoom = val["minzoom"].get<uint8_t>();
            }
            if (val["maxzoom"].is_number_integer()) {
                options.maxZoom = val["maxzoom"].get<uint8_t>();
            }
            if (val["extent"].is_number_integer()) {
                options.extent = val["extent"].get<uint32_t>();
            }
            // Style-spec buffer pixels; geojson-vt expects extent units for a 512 px tile.
            options.buffer = static_cast<uint32_t>(val.value("buffer", 128.0) * options.extent / 512.0);
            if (val["data"].is_string()) {
                geojsonSources[key] = GeoJsonVTFactory::getGeoJsonVt(key, replaceUrlParams(val["data"].get<std::string>(), sourceUrlParams), loaders, localDataProvider, stringTable, options);
            } else {
                if (type == "geobuf") throw std::invalid_argument("Geobuf source data must be a URL string");
                geojsonSources[key] = GeoJsonVTFactory::getGeoJsonVt(GeoJsonParser::getGeoJson(val["data"], *stringTable), stringTable, options);
            }
        }
    }

    std::vector<std::shared_ptr<VectorMapSourceDescription>> sourceDescriptions;
    for (auto const &[identifier, tileJson]: tileJsons) {
        context = "Source '" + identifier + "': ";
        const auto &source = json["sources"][identifier];
        errorUrl = source.contains("url") && source["url"].is_string()
            ? std::optional<std::string>(replaceUrlParams(source["url"].get<std::string>(), sourceUrlParams)) : std::nullopt;
        std::optional<::RectCoord> bounds;
        if (tileJson.contains("bounds")) {
            auto tmpBounds = std::vector<double>();
            for (auto &el: tileJson["bounds"].items()) {
                double d = el.value().get<double>();
                tmpBounds.push_back(d);
            }
            if (tmpBounds.size() == 4) {
                const auto topLeft = Coord(CoordinateSystemIdentifiers::EPSG4326(), tmpBounds[0], tmpBounds[1], 0);
                const auto bottomRight = Coord(CoordinateSystemIdentifiers::EPSG4326(), tmpBounds[2], tmpBounds[3], 0);
                bounds = RectCoord(topLeft, bottomRight);
            }
        }
        auto zoomLevelScaleFactor = tileJson.contains("zoomLevelScaleFactor") ? std::optional<float>(tileJson["zoomLevelScaleFactor"].get<float>()) : std::nullopt;
        auto adaptScaleToScreen = tileJson.contains("adaptScaleToScreen") ? std::optional<bool>(tileJson["adaptScaleToScreen"].get<bool>()) : std::nullopt;
        auto numDrawPreviousLayers = tileJson.contains("numDrawPreviousLayers") ? std::optional<int>(tileJson["numDrawPreviousLayers"].get<int>()) : std::nullopt;
        auto underzoom = tileJson.contains("underzoom") ? std::optional<bool>(tileJson["underzoom"].get<bool>()) : std::nullopt;
        auto overzoom = tileJson.contains("overzoom") ? std::optional<bool>(tileJson["overzoom"].get<bool>()) : std::nullopt;
        auto forceDrawPreviousLayers = tileJson.contains("forceDrawPreviousLayers") ? std::optional<bool>(tileJson["forceDrawPreviousLayers"].get<bool>()) : std::nullopt;
        auto crossfadeDrawPreviousLayers = tileJson.contains("crossfadeDrawPreviousLayers") ? std::optional<bool>(tileJson["crossfadeDrawPreviousLayers"].get<bool>()) : std::nullopt;

        std::optional<std::vector<int>> levels;
        int minZoom = std::numeric_limits<int>::max();
        int maxZoom = 0;
        if (tileJson.contains("levels")) {
            levels = std::vector<int>();
            for (auto &el: tileJson["levels"].items()) {
                int level = el.value().get<int>();
                levels->push_back(level);
                minZoom = std::min(minZoom, level);
                maxZoom = std::max(maxZoom, level);
            }
        }
        if (!levels.has_value()) {
            minZoom = tileJson.value("minzoom", 0);
            maxZoom = tileJson.value("maxzoom", 22);
        }
        std::optional<int32_t> coordinateReferenceSystem;
        if(tileJson.contains("crs") && tileJson["crs"].is_string()) {
            coordinateReferenceSystem = CoordinateSystemIdentifiers::fromCrsIdentifier(tileJson["crs"].get<std::string>());
        }

        auto availability = parseAvailability(tileJson, maxZoom);

        auto sourceDescription = std::make_shared<VectorMapSourceDescription>(identifier,
                                                                              firstTileUrl(tileJson),
                                                                              minZoom,
                                                                              maxZoom,
                                                                              bounds,
                                                                              zoomLevelScaleFactor,
                                                                              adaptScaleToScreen,
                                                                              numDrawPreviousLayers,
                                                                              underzoom,
                                                                              overzoom,
                                                                              forceDrawPreviousLayers,
                                                                              crossfadeDrawPreviousLayers,
                                                                              levels,
                                                                              coordinateReferenceSystem
                                                                              );
        sourceDescription->availability = std::move(availability);
        sourceDescription->availabilityIndex = loadAvailabilityIndex(tileJson, loaders, sourceUrlParams);
        sourceDescriptions.push_back(sourceDescription);
    }


    context.clear();
    errorUrl = std::nullopt;
    Tiled2dMapVectorStyleParser parser(stringTable);
    Tiled2dMapVectorStyleParser gradientParser(stringTable, true);

    std::optional<std::string> metadata;
    std::shared_ptr<Value> globalIsInteractable;
    bool persistingSymbolPlacement = false;
    std::optional<bool> use3xSprites;

    if(json["metadata"].is_object()) {
        metadata = json["metadata"].dump();
        globalIsInteractable = parser.parseValue(json["metadata"]["interactable"]);
        persistingSymbolPlacement = json["metadata"].value("persistingSymbolPlacement", false);
        
        // XXX: make this a per sprite option?
        if (json["metadata"].contains("use3xSprites")) {
            use3xSprites = json["metadata"]["use3xSprites"].get<bool>();
        }
    }

    int64_t globalTransitionDuration = 300;
    int64_t globalTransitionDelay = 0;
    InterpolatorFunction globalTransitionEasing = InterpolatorFunction::EaseInOut;
    if(json["transition"].is_object()) {
        globalTransitionDuration = json["transition"].value("duration", globalTransitionDuration);
        globalTransitionDelay = json["transition"].value("delay", globalTransitionDelay);
        globalTransitionEasing = parseTransitionEasing(json["transition"], globalTransitionEasing);
    }

    auto getSourceZoomRange = [&sourceDescriptions, &geojsonSources](const std::string &source) -> std::pair<int, int> {
        for (const auto &sourceDesc : sourceDescriptions) {
            if (sourceDesc->identifier == source) {
                // Deepest, not the source's own maxZoom: a layer over a source with availability
                // regions must still be drawn at the levels those regions reach.
                return {sourceDesc->minZoom, sourceDesc->getDeepestZoom()};
            }
        }
        for (const auto &[identifier, geojsonSource] : geojsonSources) {
            if (identifier == source) {
                return {geojsonSource->getMinZoom(), geojsonSource->getMaxZoom()};
            }
        }
        return {0, 22};
    };

    for (auto&[key, val]: json["layers"].items()) {
        context = "Layer " + key + ": ";
        if (!val.is_object() || !val.contains("id") || !val["id"].is_string() ||
            !val.contains("type") || !val["type"].is_string()) {
            throw std::invalid_argument("Expected a layer object with string id and type");
        }
        if (val["layout"].is_object() && val["layout"]["visibility"] == "none") {
            continue;
        }

        std::optional<int32_t> renderPassIndex;
        RenderPassStencilOptions renderPassStencilOptions;
        std::optional<std::string> maskSource;
        std::optional<std::string> maskSourceLayer;
        bool maskInverseRead = false;
        std::shared_ptr<Value> interactable = globalIsInteractable;
        bool layerMultiselect = false;
        bool layerSelfMasked = false;

        std::shared_ptr<Value> blendMode;
        if (val["metadata"].is_object()) {
            if (val["metadata"]["render-pass-index"].is_number()) {
                renderPassIndex = val["metadata"].value("render-pass-index", 0);
            }
            if (!val["metadata"]["interactable"].is_null()) {
                interactable = parser.parseValue(val["metadata"]["interactable"]);
            }
            if (!val["metadata"]["multiselect"].is_null()) {
                layerMultiselect = val["metadata"].value("multiselect", false);
            }
            if (!val["metadata"]["selfMasked"].is_null()) {
                layerSelfMasked = val["metadata"].value("selfMasked", false);
            }
            if (!val["metadata"]["blend-mode"].is_null()) {
                blendMode = parser.parseValue(val["metadata"]["blend-mode"]);
            }
        }
        if (val["mask-source"].is_string()) {
            maskSource = val["mask-source"].get<std::string>();
        }
        if (val["mask-source-layer"].is_string()) {
            maskSourceLayer = val["mask-source-layer"].get<std::string>();
        }
        if (val["mask-mode"].is_string()) {
            const auto maskMode = val["mask-mode"].get<std::string>();
            maskInverseRead = maskMode == "outside";
        }
        if (val["render-pass"].is_object()) {
            const auto &renderPass = val["render-pass"];
            if (renderPass.contains("index") && renderPass["index"].is_number()) {
                renderPassIndex = renderPass.value("index", 0);
            }
            if (renderPass.contains("stencil") && renderPass["stencil"].is_object()) {
                const auto &stencil = renderPass["stencil"];
                const bool write = stencil.value("write", false) || stencil.value("stencil-only", false);
                const bool read = stencil.value("read", false) || stencil.value("inverse-read", false);
                const bool clearBefore = stencil.value("clear-before-render", stencil.value("clear-before", write));
                const bool cleanupAfter = stencil.value("cleanup-after-render", stencil.value("cleanup-after", true));
                bool inverseRead = stencil.value("inverse-read", false);
                if (write) {
                    renderPassStencilOptions.write.writeMask = StencilBits::geometryMask;
                    renderPassStencilOptions.write.reference = StencilBits::geometryMask;
                    if (clearBefore) {
                        renderPassStencilOptions.clearBefore.clearMask = StencilBits::geometryMask;
                    }
                    if (cleanupAfter) {
                        renderPassStencilOptions.clearAfter.clearMask = StencilBits::geometryMask;
                    }
                }
                if (read) {
                    renderPassStencilOptions.read.readMask = StencilBits::geometryMask;
                    renderPassStencilOptions.read.reference = inverseRead ? StencilBits::none : StencilBits::geometryMask;
                    if (clearBefore) {
                        renderPassStencilOptions.clearBefore.clearMask = StencilBits::geometryMask;
                    }
                    if (cleanupAfter) {
                        renderPassStencilOptions.clearAfter.clearMask = StencilBits::geometryMask;
                    }
                }
                if (stencil.contains("mode") && stencil["mode"].is_string() && stencil["mode"].get<std::string>() == "outside") {
                    inverseRead = true;
                    renderPassStencilOptions.read.readMask = StencilBits::geometryMask;
                    renderPassStencilOptions.read.reference = StencilBits::none;
                }
            }
        }

        auto addLayer = [&layers, &renderPassStencilOptions, &maskSource, &maskSourceLayer, &maskInverseRead](const std::shared_ptr<VectorLayerDescription> &layer) {
            layer->renderPassStencilOptions = renderPassStencilOptions;
            layer->maskSource = maskSource;
            layer->maskSourceLayer = maskSourceLayer;
            layer->maskInverseRead = maskInverseRead;
            layers.push_back(layer);
        };

        int64_t transitionDuration = globalTransitionDuration;
        int64_t transitionDelay = globalTransitionDelay;
        InterpolatorFunction transitionEasing = globalTransitionEasing;
        if(val["transition"].is_object()) {
            transitionDuration = val["transition"].value("duration", transitionDuration);
            transitionDelay = val["transition"].value("delay", transitionDelay);
            transitionEasing = parseTransitionEasing(val["transition"], transitionEasing);
        }
        int64_t featureStateTransitionDuration = transitionDuration;
        int64_t featureStateTransitionDelay = transitionDelay;
        InterpolatorFunction featureStateTransitionEasing = transitionEasing;
        if (val["transition-feature-state"].is_object()) {
            featureStateTransitionDuration = val["transition-feature-state"].value("duration", featureStateTransitionDuration);
            featureStateTransitionDelay = val["transition-feature-state"].value("delay", featureStateTransitionDelay);
            featureStateTransitionEasing = parseTransitionEasing(val["transition-feature-state"], featureStateTransitionEasing);
        }

        if (val["type"] == "background") {
            auto layerDesc = std::make_shared<BackgroundVectorLayerDescription>(val["id"],
                                                                                BackgroundVectorStyle(parser.parseValue(val["paint"]["background-color"]),
                                                                                                      parser.parseValue(val["paint"]["background-pattern"]),
                                                                                                      blendMode,
                                                                                                      parser.parseValue(val["paint"]["background-grid-color"])),
                                                                                renderPassIndex,
                                                                                interactable);
            addLayer(layerDesc);

        } else if (val["type"] == "raster" && rasterSourceMap.count(val["source"]) != 0) {
            const auto &source = rasterSourceMap[val["source"]];
            std::optional<RasterTextureLookup> textureLookup = std::nullopt;
            if (val["paint"]["raster-texture-lookup"].is_object()) {
                const auto &lookup = val["paint"]["raster-texture-lookup"];
                if (lookup["sprite"].is_string() && lookup["zoom-min"].is_number() && lookup["zoom-max"].is_number()) {
                    const double zoomMin = lookup["zoom-min"].get<double>();
                    const double zoomMax = lookup["zoom-max"].get<double>();
                    if (zoomMin != zoomMax) {
                        RasterTextureLookupMode mode = RasterTextureLookupMode::MONO;
                        bool validMode = true;
                        if (lookup.contains("mode")) {
                            if (!lookup["mode"].is_string()) {
                                LogError <<= "Ignoring raster texture lookup for layer " + val["id"].get<std::string>() + ": mode must be a string.";
                                validMode = false;
                            } else {
                                const auto modeString = lookup["mode"].get<std::string>();
                                if (modeString == "mono") {
                                    mode = RasterTextureLookupMode::MONO;
                                } else if (modeString == "dual") {
                                    mode = RasterTextureLookupMode::DUAL;
                                } else if (modeString == "quad") {
                                    mode = RasterTextureLookupMode::QUAD;
                                } else {
                                    LogError <<= "Ignoring raster texture lookup for layer " + val["id"].get<std::string>() + ": unsupported mode '" + modeString + "'.";
                                    validMode = false;
                                }
                            }
                        }
                        if (validMode) {
                            textureLookup = RasterTextureLookup(SpriteIconId(lookup["sprite"].get<std::string>()), zoomMin, zoomMax, mode);
                            if (auto option = lookup.find("clamp-to-tile-zoom"); option != lookup.end()) {
                                if (option->is_boolean()) {
                                    textureLookup->clampToTileZoom = option->get<bool>();
                                } else {
                                    LogError <<= "Ignoring clamp-to-tile-zoom for layer " + val["id"].get<std::string>() + ": expected a boolean.";
                                }
                            }
                        }
                    } else {
                        LogError <<= "Ignoring raster texture lookup for layer " + val["id"].get<std::string>() + ": zoom-min and zoom-max must differ.";
                    }
                } else {
                    LogError <<= "Ignoring raster texture lookup for layer " + val["id"].get<std::string>() + ": sprite, zoom-min and zoom-max are required.";
                }
            }
            RasterVectorStyle style = RasterVectorStyle(parser.parseValue(val["paint"]["raster-opacity"]),
                                                        parser.parseValue(val["paint"]["raster-brightness-min"]),
                                                        parser.parseValue(val["paint"]["raster-brightness-max"]),
                                                        parser.parseValue(val["paint"]["raster-contrast"]),
                                                        parser.parseValue(val["paint"]["raster-saturation"]),
                                                        parser.parseValue(val["metadata"]["raster-gamma"]),
                                                        parser.parseValue(val["metadata"]["raster-brightness-shift"]),
                                                        blendMode);
            std::shared_ptr<Value> filter = parser.parseValue(val["filter"]);

            // TODO
            [[maybe_unused]]
            bool underzoom = source->underzoom && !val.contains("minzoom");
            [[maybe_unused]]
            bool overzoom = source->overzoom && !val.contains("maxzoom");

            auto layer = std::make_shared<RasterVectorLayerDescription>(val["id"],
                                                                        source,
                                                                        val.value("minzoom", source->minZoom),
                                                                        val.value("maxzoom", source->getDeepestZoom()),
                                                                        filter,
                                                                        renderPassIndex,
                                                                        interactable,
                                                                        style,
                                                                        textureLookup);
            addLayer(layer);
            if (maskSource && maskSourceLayer) {
                const int maskLayerMaxZoom = overzoom ? std::numeric_limits<int>::max() : layer->maxZoom;
                const auto key = std::make_tuple(*maskSource, *maskSourceLayer, layer->minZoom, maskLayerMaxZoom);
                const auto [mask, inserted] = rasterMaskIdentifiers.try_emplace(key, "__raster_mask_" + layer->identifier);
                layer->maskLayerIdentifier = mask->second;
                if (!inserted) {
                    continue;
                }
                const auto [maskSourceMinZoom, maskSourceMaxZoom] = getSourceZoomRange(*maskSource);
                auto maskStyle = PolygonVectorStyle(nullptr, parser.parseValue(0.0), nullptr, blendMode, true, nullptr);
                auto maskLayer = std::make_shared<PolygonVectorLayerDescription>(
                    *layer->maskLayerIdentifier,
                    *maskSource,
                    *maskSourceLayer,
                    layer->minZoom,
                    maskLayerMaxZoom,
                    maskSourceMinZoom,
                    maskSourceMaxZoom,
                    nullptr,
                    maskStyle,
                    std::nullopt,
                    nullptr,
                    false,
                    false);
                maskLayer->isRasterMask = true;
                layers.push_back(maskLayer);
            }
        } else if (val["type"] == "line") {

            std::shared_ptr<Value> filter = parser.parseValue(val["filter"]);
            LineVectorStyle style = LineVectorStyle(
                    parser.parseValue(val["paint"]["line-color"]),
                    parser.parseValue(val["paint"]["line-opacity"]),
                    parser.parseValue(val["paint"]["line-width"]),
                    parser.parseValue(val["paint"]["line-gap-width"]),
                    parser.parseValue(val["paint"]["line-dasharray"]),
                    parser.parseValue(val["paint"]["line-blur"]),
                    parser.parseValue(val["layout"]["line-cap"]),
                    parser.parseValue(val["layout"]["line-join"]),
                    parser.parseValue(val["paint"]["line-offset"]),
                    blendMode,
                    parser.parseValue(val["paint"]["line-dotted"]),
                    parser.parseValue(val["paint"]["line-dotted-skew"]),
                    parser.parseValue(val["paint"]["line-dash-fade"]),
                    parser.parseValue(val["paint"]["line-dash-animation-speed"]),
                    gradientParser.parseValue(val["paint"]["line-gradient"]),
                    parser.parseValue(val["paint"]["line-trim-offset"]),
                    parser.parseValue(val["paint"]["line-trim-color"]),
                    parser.parseValue(val["paint"]["line-trim-fade-range"])
            );

            style.lineVertical = val["layout"]["line-vertical"].is_boolean() && val["layout"]["line-vertical"].get<bool>();
            style.lineAnchorEvaluator.updateValue(parser.parseValue(val["paint"]["line-anchor"]));
            style.lineVerticalFadeEvaluator.updateValue(parser.parseValue(val["paint"]["line-vertical-fade"]));

            if (style.lineGradient) {
                const auto gradientKeys = style.lineGradient->getUsedKeys();
                const bool featureDependent = !gradientKeys.propertyPrefixes.empty() || !gradientKeys.featureStateKeys.empty() ||
                    std::any_of(gradientKeys.usedKeys.begin(), gradientKeys.usedKeys.end(), [](auto key) { return key != ValueKeys::ZOOM; });
                const auto sourceName = val["source"].get<std::string>();
                const auto &sourceJson = json["sources"][sourceName];
                if (featureDependent || (sourceJson.value("type", "") != "geojson" && sourceJson.value("type", "") != "geobuf") || !sourceJson.value("lineMetrics", false) ||
                    !val["paint"]["line-pattern"].is_null()) {
                    LogError <<= "line-gradient requires a GeoJSON or Geobuf source with lineMetrics and no line-pattern";
                    style.lineGradient.reset();
                }
            }
            if (style.lineTrimOffsetEvaluator.getValue() && !geojsonSources.contains(val["source"].get<std::string>())) {
                LogError <<= "line-trim-offset requires a GeoJSON or Geobuf source";
                style.lineTrimOffsetEvaluator.updateValue(nullptr);
            }
            // Trim is a layer-level property, so feature-dependent expressions are unsupported.
            const auto featureDependent = [](const std::shared_ptr<Value> &value) {
                if (!value) return false;
                const auto keys = value->getUsedKeys();
                return !keys.propertyPrefixes.empty() || !keys.featureStateKeys.empty() || std::any_of(keys.usedKeys.begin(), keys.usedKeys.end(), [](auto key) { return key != ValueKeys::ZOOM; });
            };
            if (featureDependent(style.lineTrimOffsetEvaluator.getValue()) || featureDependent(style.lineTrimColorEvaluator.getValue()) ||
                featureDependent(style.lineTrimFadeEvaluator.getValue())) {
                LogError <<= "Feature-dependent line trimming is unsupported";
                style.lineTrimOffsetEvaluator.updateValue(nullptr);
                style.lineTrimColorEvaluator.updateValue(nullptr);
                style.lineTrimFadeEvaluator.updateValue(nullptr);
            }
            int minZoom = 0;
            int maxZoom = 22;
            for (const auto &sourceDesc : sourceDescriptions) {
                if (sourceDesc->identifier == val["source"]) {
                    minZoom = sourceDesc->minZoom;
                    maxZoom = sourceDesc->maxZoom;
                }
            }
            for (const auto &[identifier, source] : geojsonSources) {
                if (identifier == val["source"]) {
                    minZoom = source->getMinZoom();
                    maxZoom = source->getMaxZoom();
                }
            }

            float selectionSizeFactor = 1.0;
            if (!val["metadata"].is_null()) {
                selectionSizeFactor = val["metadata"].value("selection-size-factor", 1.0);
            }

            auto layerDesc = std::make_shared<LineVectorLayerDescription>(
                    val["id"],
                    val["source"],
                    val.value("source-layer", ""),
                    val.value("minzoom", 0),
                    val.value("maxzoom", 24),
                    minZoom,
                    maxZoom,
                    filter,
                    style,
                    renderPassIndex,
                    interactable,
                    layerMultiselect,
                    layerSelfMasked,
                    selectionSizeFactor);

            addLayer(layerDesc);

        } else if (val["type"] == "circle") {
            std::shared_ptr<Value> filter = parser.parseValue(val["filter"]);

            CircleVectorStyle style(parser.parseValue(val["paint"]["circle-color"]),
                                    parser.parseValue(val["paint"]["circle-opacity"]),
                                    parser.parseValue(val["paint"]["circle-radius"]),
                                    parser.parseValue(val["paint"]["circle-stroke-color"]),
                                    parser.parseValue(val["paint"]["circle-stroke-opacity"]),
                                    parser.parseValue(val["paint"]["circle-stroke-width"]),
                                    blendMode);

            float selectionSizeFactor = 1.0f;
            if (!val["metadata"].is_null()) {
                selectionSizeFactor = val["metadata"].value("selection-size-factor", 1.0f);
            }

            int minZoom = 0;
            int maxZoom = 22;
            for (const auto &sourceDesc : sourceDescriptions) {
                if (sourceDesc->identifier == val["source"]) {
                    minZoom = sourceDesc->minZoom;
                    maxZoom = sourceDesc->maxZoom;
                }
            }
            for (const auto &[identifier, source] : geojsonSources) {
                if (identifier == val["source"]) {
                    minZoom = source->getMinZoom();
                    maxZoom = source->getMaxZoom();
                }
            }

            auto layerDesc = std::make_shared<CircleVectorLayerDescription>(val["id"],
                                                                            val["source"],
                                                                            val.value("source-layer", ""),
                                                                            val.value("minzoom", 0),
                                                                            val.value("maxzoom", 24),
                                                                            minZoom,
                                                                            maxZoom,
                                                                            filter,
                                                                            style,
                                                                            renderPassIndex,
                                                                            interactable,
                                                                            layerMultiselect,
                                                                            layerSelfMasked,
                                                                            selectionSizeFactor);
            addLayer(layerDesc);
        } else if (val["type"] == "symbol") {

            SymbolVectorStyle style(parser.parseValue(val["layout"]["text-size"]),
                                    parser.parseValue(val["paint"]["text-color"]),
                                    parser.parseValue(val["paint"]["text-halo-color"]),
                                    parser.parseValue(val["paint"]["text-halo-width"]),
                                    parser.parseValue(val["paint"]["text-halo-blur"]),
                                    parser.parseValue(val["paint"]["text-opacity"]),
                                    parser.parseValue(val["layout"]["text-font"]),
                                    parser.parseValue(val["layout"]["text-field"]),
                                    parser.parseValue(val["layout"]["text-transform"]),
                                    parser.parseValue(val["layout"]["text-offset"]),
                                    parser.parseValue(val["layout"]["text-radial-offset"]),
                                    parser.parseValue(val["layout"]["text-padding"]),
                                    parser.parseValue(val["layout"]["text-anchor"]),
                                    parser.parseValue(val["layout"]["text-justify"]),
                                    parser.parseValue(val["layout"]["text-variable-anchor"]),
                                    parser.parseValue(val["layout"]["text-rotate"]),
                                    parser.parseValue(val["layout"]["text-allow-overlap"]),
                                    parser.parseValue(val["layout"]["text-rotation-alignment"]),
                                    parser.parseValue(val["layout"]["text-optional"]),
                                    parser.parseValue(val["layout"]["symbol-sort-key"]),
                                    parser.parseValue(val["layout"]["symbol-spacing"]),
                                    parser.parseValue(val["layout"]["symbol-placement"]),
                                    parser.parseValue(val["layout"]["icon-rotation-alignment"]),
                                    parser.parseValue(val["layout"]["icon-image"]),
                                    parser.parseValue(val["layout"]["icon-image-custom-provider"]),
                                    parser.parseValue(val["layout"]["icon-anchor"]),
                                    parser.parseValue(val["layout"]["icon-offset"]),
                                    parser.parseValue(val["layout"]["icon-size"]),
                                    parser.parseValue(val["layout"]["icon-allow-overlap"]),
                                    parser.parseValue(val["layout"]["icon-padding"]),
                                    parser.parseValue(val["layout"]["icon-text-fit"]),
                                    parser.parseValue(val["layout"]["icon-text-fit-padding"]),
                                    parser.parseValue(val["paint"]["icon-opacity"]),
                                    parser.parseValue(val["layout"]["icon-rotate"]),
                                    parser.parseValue(val["layout"]["icon-optional"]),
                                    parser.parseValue(val["layout"]["text-line-height"]),
                                    parser.parseValue(val["layout"]["text-letter-spacing"]),
                                    parser.parseValue(val["layout"]["text-max-width"]),
                                    parser.parseValue(val["layout"]["text-max-angle"]),
                                    parser.parseValue(val["layout"]["symbol-z-order"]),
                                    blendMode,
                                    transitionDuration,
                                    transitionDelay,
                                    transitionEasing,
                                    featureStateTransitionDuration,
                                    featureStateTransitionDelay,
                                    featureStateTransitionEasing,
                                    parser.parseValue(val["layout"]["text-pitch-alignment"]));

            std::shared_ptr<Value> filter = parser.parseValue(val["filter"]);

            int minZoom = 0;
            int maxZoom = 22;
            for (const auto &sourceDesc : sourceDescriptions) {
                if (sourceDesc->identifier == val["source"]) {
                    minZoom = sourceDesc->minZoom;
                    maxZoom = sourceDesc->maxZoom;
                }
            }
            for (const auto &[identifier, source] : geojsonSources) {
                if (identifier == val["source"]) {
                    minZoom = source->getMinZoom();
                    maxZoom = source->getMaxZoom();
                }
            }

            auto layerDesc = std::make_shared<SymbolVectorLayerDescription>(val["id"],
                                                                            val["source"],
                                                                            val.value("source-layer", ""),
                                                                            val.value("minzoom", 0),
                                                                            val.value("maxzoom", 24),
                                                                            minZoom,
                                                                            maxZoom,
                                                                            filter,
                                                                            style,
                                                                            renderPassIndex,
                                                                            interactable,
                                                                            layerSelfMasked); // in-layer layerMultiselect not yet supported
            layerDesc->featureStateTransitions = val["transition"].is_object() || val["transition-feature-state"].is_object();
            layerDesc->keepAlive = parser.parseValue(val["metadata"]["keep-alive"]);
            addLayer(layerDesc);
        } else if (val["type"] == "fill") {
            std::shared_ptr<Value> filter = parser.parseValue(val["filter"]);
            const auto &metadata = val["metadata"];
            const bool singleCoverage = metadata.is_object() && metadata.contains("single-coverage") &&
                                        metadata["single-coverage"].is_boolean() &&
                                        metadata["single-coverage"].get<bool>();

            PolygonVectorStyle style(parser.parseValue(val["paint"]["fill-color"]),
                                     parser.parseValue(val["paint"]["fill-opacity"]),
                                     parser.parseValue(val["paint"]["fill-pattern"]),
                                     blendMode,
                                     (!val["layout"]["fadeInPattern"].is_null()) && val["layout"].value("fadeInPattern", false),
                                     parser.parseValue(val["paint"]["stripe-width"]));
            int minZoom = 0;
            int maxZoom = 22;
            for (const auto &sourceDesc : sourceDescriptions) {
                if (sourceDesc->identifier == val["source"]) {
                    minZoom = sourceDesc->minZoom;
                    maxZoom = sourceDesc->maxZoom;
                }
            }
            for (const auto &[identifier, source] : geojsonSources) {
                if (identifier == val["source"]) {
                    minZoom = source->getMinZoom();
                    maxZoom = source->getMaxZoom();
                }
            }

            auto layerDesc = std::make_shared<PolygonVectorLayerDescription>(val["id"],
                                                                             val["source"],
                                                                             val.value("source-layer", ""),
                                                                             val.value("minzoom", 0),
                                                                             val.value("maxzoom", 24),
                                                                             minZoom,
                                                                             maxZoom,
                                                                             filter,
                                                                             style,
                                                                             renderPassIndex,
                                                                             interactable,
                                                                             layerMultiselect,
                                                                             layerSelfMasked,
                                                                             singleCoverage);

            addLayer(layerDesc);
        } else if (val["type"] == "fill-extrusion") {
            std::shared_ptr<Value> filter = parser.parseValue(val["filter"]);

            PolygonExtrusionVectorStyle style(parser.parseValue(val["paint"]["fill-extrusion-color"]),
                                     parser.parseValue(val["paint"]["fill-extrusion-opacity"]),
                                     blendMode);
            style.extrusionLineWidthEvaluator.updateValue(parser.parseValue(val["paint"]["fill-extrusion-line-width"]));
            style.extrusionPatternEvaluator.updateValue(parser.parseValue(val["paint"]["fill-extrusion-pattern"]));
            style.extrusionHeightEvaluator.updateValue(parser.parseValue(val["paint"]["fill-extrusion-height"]));
            style.extrusionBaseEvaluator.updateValue(parser.parseValue(val["paint"]["fill-extrusion-base"]));
            style.extrusionRadiusEvaluator.updateValue(parser.parseValue(val["layout"]["fill-extrusion-edge-radius"]));
            style.extrusionScaleEvaluator.updateValue(parser.parseValue(val["paint"]["fill-extrusion-vertical-scale"]));
            style.extrusionRoundedRoofEvaluator.updateValue(parser.parseValue(val["paint"]["fill-extrusion-rounded-roof"]));
            style.extrusionGradientEvaluator.updateValue(parser.parseValue(val["paint"]["fill-extrusion-vertical-gradient"]));
            style.extrusionHeightAlignmentEvaluator.updateValue(parser.parseValue(val["paint"]["fill-extrusion-height-alignment"]));
            style.extrusionBaseAlignmentEvaluator.updateValue(parser.parseValue(val["paint"]["fill-extrusion-base-alignment"]));

            int minZoom = 0;
            int maxZoom = 22;
            for (const auto &sourceDesc : sourceDescriptions) {
                if (sourceDesc->identifier == val["source"]) {
                    minZoom = sourceDesc->minZoom;
                    maxZoom = sourceDesc->maxZoom;
                }
            }
            for (const auto &[identifier, source] : geojsonSources) {
                if (identifier == val["source"]) {
                    minZoom = source->getMinZoom();
                    maxZoom = source->getMaxZoom();
                }
            }

            auto layerDesc = std::make_shared<PolygonExtrusionVectorLayerDescription>(val["id"],
                                                                             val["source"],
                                                                             val.value("source-layer", ""),
                                                                             val.value("minzoom", 0),
                                                                             val.value("maxzoom", 24),
                                                                             minZoom,
                                                                             maxZoom,
                                                                             filter,
                                                                             style,
                                                                             renderPassIndex,
                                                                             interactable,
                                                                             layerMultiselect,
                                                                             false);

            addLayer(layerDesc);
        }
    }


    context.clear();
    // https://maplibre.org/maplibre-style-spec/sprite/#multiple-sprite-sources
    std::vector<SpriteSourceDescription> sprites;
    if (json["sprite"].is_string()) {
        sprites.emplace_back("default", json["sprite"].get<std::string>());
    } else if (json["sprite"].is_array()) {
        for (const auto &sprite : json["sprite"]) {
            sprites.emplace_back(sprite["id"].get<std::string>(), sprite["url"].get<std::string>());
        }
    }

    // https://maplibre.org/maplibre-style-spec/terrain/
    std::shared_ptr<TerrainDescription> terrain;
    if (json["terrain"].is_object() && json["terrain"]["source"].is_string()) {
        const auto terrainSource = json["terrain"]["source"].get<std::string>();
        if (rasterDemSourceMap.count(terrainSource) != 0) {
            terrain = std::make_shared<TerrainDescription>(terrainSource, json["terrain"].value("exaggeration", 1.0));
        } else {
            LogError <<= "terrain references unknown raster-dem source " + terrainSource + ", terrain will be ignored.";
        }
    }

    std::optional<std::string> glyphsUrl;
    if (json["glyphs"].is_string()) {
        auto url = replaceUrlParams(json["glyphs"].get<std::string>(), sourceUrlParams);
        if (!url.empty()) glyphsUrl = std::move(url);
    }

    auto mapDesc = std::make_shared<VectorMapDescription>(layerName,
                                                          sourceDescriptions,
                                                          layers,
                                                          sprites,
                                                          geojsonSources,
                                                          persistingSymbolPlacement,
                                                          use3xSprites,
                                                          rasterDemSourceMap,
                                                          terrain,
                                                          glyphsUrl);
    return Tiled2dMapVectorLayerParserResult(mapDesc, LoaderStatus::OK, "", metadata);
    } catch (const std::exception &ex) {
        return Tiled2dMapVectorLayerParserResult(nullptr, LoaderStatus::ERROR_OTHER, context + ex.what(), std::nullopt, errorUrl);
    }
};
