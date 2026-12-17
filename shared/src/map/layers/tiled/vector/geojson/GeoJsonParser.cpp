/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "GeoJsonParser.h"
#include "CoordinateSystemIdentifiers.h"
#include "GeoJsonLine.h"

#include "IDGenerator.h"

// Check if a JSON value is an array. This is useful to check explicitly before
// expecting to iterate over an array; iteration will "work" for other types
// too, but might allow too far off-spec data structures (e.g. ["foo", "bar"] vs. {"_whatever_": "foo", "_something_": "bar"})
static void checkIsArray(const nlohmann::json &val, const char *name) {
    if (!val.is_array()) {
        throw nlohmann::json::type_error::create(399, std::string("\"") + name + "\" must be array, but is " + val.type_name(),
                                                 &val);
    }
}

static Coord parseCoordinate(const nlohmann::json &json) {
    return Coord(CoordinateSystemIdentifiers::EPSG4326(), json.at(0).get<double>(), json.at(1).get<double>(), 0.0f);
}

static std::shared_ptr<GeoJsonGeometry> parsePoint(const nlohmann::json &coordinates) {
    auto geometry = std::make_shared<GeoJsonGeometry>();
    geometry->coordinates.emplace_back(std::vector<Coord>{parseCoordinate(coordinates)});
    return geometry;
}

static Coord getPoint(const nlohmann::json &coordinates) { return parseCoordinate(coordinates); }

static std::shared_ptr<GeoJsonGeometry> parseMultiPoint(const nlohmann::json &coordinates) {
    auto geometry = std::make_shared<GeoJsonGeometry>();
    checkIsArray(coordinates, "coordinates");
    for (const auto &coord : coordinates) {
        geometry->coordinates.emplace_back(std::vector<Coord>{parseCoordinate(coord)});
    }
    return geometry;
}

static std::shared_ptr<GeoJsonGeometry> parseLineString(const nlohmann::json &coordinates) {
    auto geometry = std::make_shared<GeoJsonGeometry>();
    std::vector<Coord> lineCoords;
    checkIsArray(coordinates, "coordinates");
    for (const auto &coord : coordinates) {
        lineCoords.emplace_back(parseCoordinate(coord));
    }
    geometry->coordinates.emplace_back(lineCoords);
    return geometry;
}

static std::shared_ptr<GeoJsonGeometry> parseMultiLineString(const nlohmann::json &coordinates) {
    auto geometry = std::make_shared<GeoJsonGeometry>();
    checkIsArray(coordinates, "coordinates");
    for (const auto &line : coordinates) {
        std::vector<Coord> lineCoords;
        for (const auto &coord : line) {
            lineCoords.emplace_back(parseCoordinate(coord));
        }
        geometry->coordinates.emplace_back(lineCoords);
    }
    return geometry;
}

static std::shared_ptr<GeoJsonGeometry> parsePolygon(const nlohmann::json &coordinates) {
    auto geometry = std::make_shared<GeoJsonGeometry>();
    std::vector<Coord> outside;
    std::vector<std::vector<Coord>> holes;

    checkIsArray(coordinates, "coordinates");
    for (const auto &ring : coordinates) {
        if (ring.is_array()) {
            std::vector<Coord> parsedRing;
            for (const auto &coord : ring) {
                parsedRing.emplace_back(parseCoordinate(coord));
            }
            if (outside.empty()) {
                outside = parsedRing;
            } else {
                holes.emplace_back(parsedRing);
            }
        }
    }

    geometry->coordinates.emplace_back(outside);
    geometry->holes.emplace_back(holes);
    return geometry;
}

static std::shared_ptr<GeoJsonGeometry> parseMultiPolygon(const nlohmann::json &coordinates) {
    auto geometry = std::make_shared<GeoJsonGeometry>();

    checkIsArray(coordinates, "coordinates");
    for (const auto &polygons : coordinates) {
        std::vector<Coord> outside;
        std::vector<std::vector<Coord>> holes;

        for (const auto &ring : polygons) {
            if (ring.is_array()) {
                std::vector<Coord> parsedRing;
                for (const auto &coord : ring) {
                    parsedRing.emplace_back(parseCoordinate(coord));
                }
                if (outside.empty()) {
                    outside = parsedRing;
                } else {
                    holes.emplace_back(parsedRing);
                }
            }
        }

        geometry->coordinates.emplace_back(outside);
        geometry->holes.emplace_back(holes);
    }

    return geometry;
}

static VectorLayerFeatureInfo getFeatureInfo(const nlohmann::json &properties, const std::string &identifier) {

    auto info = VectorLayerFeatureInfo(identifier, {});

    if (properties.is_object()) {
        for (const auto &[key, val] : properties.items()) {
            if (val.is_string()) {
                info.properties.insert({key, VectorLayerFeatureInfoValue(val.get<std::string>(), std::nullopt, std::nullopt,
                                                                         std::nullopt, std::nullopt, std::nullopt, std::nullopt)});
            } else if (val.is_number_integer()) {
                info.properties.insert({key, VectorLayerFeatureInfoValue(std::nullopt, std::nullopt, val.get<int64_t>(),
                                                                         std::nullopt, std::nullopt, std::nullopt, std::nullopt)});
            } else if (val.is_number_float()) {
                info.properties.insert({key, VectorLayerFeatureInfoValue(std::nullopt, val.get<float>(), std::nullopt, std::nullopt,
                                                                         std::nullopt, std::nullopt, std::nullopt)});
            } else if (val.is_boolean()) {
                info.properties.insert({key, VectorLayerFeatureInfoValue(std::nullopt, std::nullopt, std::nullopt, val.get<bool>(),
                                                                         std::nullopt, std::nullopt, std::nullopt)});
            } else if (val.is_array() && !val.empty() && val[0].is_number()) {
                std::vector<float> valueArray;
                valueArray.reserve(val.size());
                for (const auto &value : val) {
                    valueArray.emplace_back(value.get<float>());
                }

                info.properties.insert({key, VectorLayerFeatureInfoValue(std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                                                         std::nullopt, valueArray, std::nullopt)});
            } else if (val.is_array() && !val.empty() && val[0].is_string()) {
                std::vector<std::string> valueArray;
                valueArray.reserve(val.size());
                for (const auto &value : val) {
                    valueArray.push_back(value.get<std::string>());
                }

                info.properties.insert({key, VectorLayerFeatureInfoValue(std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                                                         std::nullopt, std::nullopt, valueArray)});
            }
        }
    }

    return info;
}

static FeatureContext::mapType parseProperties(const nlohmann::json &properties, StringInterner &stringTable) {
    FeatureContext::mapType propertyMap;
    if (properties.is_object()) {
        for (const auto &[keyStr, val] : properties.items()) {
            InternedString key = stringTable.add(keyStr);
            if (val.is_string()) {
                propertyMap.emplace_back(key, val.get<std::string>());
            } else if (val.is_number_integer()) {
                propertyMap.emplace_back(key, val.get<int64_t>());
            } else if (val.is_number_float()) {
                propertyMap.emplace_back(key, val.get<float>());
            } else if (val.is_boolean()) {
                propertyMap.emplace_back(key, val.get<bool>());
            } else if (val.is_array() && !val.empty() && val[0].is_number()) {
                std::vector<float> valueArray;
                valueArray.reserve(val.size());
                for (const auto &value : val) {
                    valueArray.emplace_back(value.get<float>());
                }
                propertyMap.emplace_back(key, FeatureContext::valueType(valueArray));
            } else if (val.is_array() && !val.empty() && val[0].is_string()) {
                std::vector<std::string> valueArray;
                valueArray.reserve(val.size());
                for (const auto &value : val) {
                    valueArray.push_back(value.get<std::string>());
                }
                propertyMap.emplace_back(key, valueArray);
            }
        }
    }

    return propertyMap;
}

/** Decode `geometry` as a Geometry Object.
 * @throws
 */
static std::tuple<std::shared_ptr<GeoJsonGeometry>, vtzero::GeomType> parseGeometry(const nlohmann::json &geometryJson) {

    const auto &geometryTypeNode = geometryJson.at("type");
    const auto &geometryType = geometryTypeNode.get<std::string>();
    const auto &coordinates = geometryJson.at("coordinates");
    std::shared_ptr<GeoJsonGeometry> geometry;
    vtzero::GeomType geomType;
    if (geometryType == "Point") {
        geometry = parsePoint(coordinates);
        geomType = vtzero::GeomType::POINT;
    } else if (geometryType == "MultiPoint") {
        geometry = parseMultiPoint(coordinates);
        geomType = vtzero::GeomType::POINT;
    } else if (geometryType == "LineString") {
        geometry = parseLineString(coordinates);
        geomType = vtzero::GeomType::LINESTRING;
    } else if (geometryType == "MultiLineString") {
        geometry = parseMultiLineString(coordinates);
        geomType = vtzero::GeomType::LINESTRING;
    } else if (geometryType == "Polygon") {
        geometry = parsePolygon(coordinates);
        geomType = vtzero::GeomType::POLYGON;
    } else if (geometryType == "MultiPolygon") {
        geometry = parseMultiPolygon(coordinates);
        geomType = vtzero::GeomType::POLYGON;
    } else if (geometryType == "GeometryCollection") {
        // Note: GeometryCollection explicitly not supported.
        // Could be returned as individual geometries and then clone the properties of the associated Feature.
        throw nlohmann::json::other_error::create(599, "unsupported geometry type \"GeometryCollection\"", &geometryTypeNode);
    } else {
        throw nlohmann::json::other_error::create(599, std::string("unknown geometry type \"") + geometryType + "\"",
                                                  &geometryTypeNode);
    }
    return std::make_tuple(std::move(geometry), geomType);
}

/** Decode `feature` as a Feature Object.
 * @throws
 */
static std::shared_ptr<GeoJsonGeometry> parseFeature(const nlohmann::json &feature, IDGenerator &idGenerator, StringInterner &stringTable) {

    auto [geometry, geomType] = parseGeometry(feature.at("geometry"));

    const auto &properties = feature.contains("properties") ? parseProperties(feature["properties"], stringTable) : FeatureContext::mapType();

    if (feature.contains("id") && feature["id"].is_string()) {
        geometry->featureContext = std::make_shared<FeatureContext>(geomType, properties, feature["id"].get<std::string>());
    } else if (feature.contains("id") &&
               (feature["id"].is_number_unsigned() ||
                (feature["id"].is_number_integer() && feature["id"].get<int64_t>() >= 0))) {
        // Feature state addresses numeric IDs directly, without hashing or generating a replacement ID.
        geometry->featureContext = std::make_shared<FeatureContext>(geomType, properties, feature["id"].get<uint64_t>());
    } else {
        geometry->featureContext = std::make_shared<FeatureContext>(geomType, properties, idGenerator.generateId());
    }
    return geometry;
}

static std::shared_ptr<GeoJsonGeometry> parseCollectionFeature(const nlohmann::json &feature,
                                                              IDGenerator &generator, StringInterner &stringTable) {
    // In a FeatureCollection a missing type is tolerated, but a conflicting type is invalid.
    if (feature.contains("type")) {
        auto type = feature.at("type").get<std::string>();
        if (type != "Feature") {
            throw nlohmann::json::other_error::create(
                599, std::string("\"type\" must be \"Feature\" but is \"") + type + "\"", &feature.at("type"));
        }
    }
    return parseFeature(feature, generator, stringTable);
}

std::shared_ptr<GeoJson> GeoJsonParser::getGeoJson(const nlohmann::json &geojson, StringInterner &stringTable) {
    IDGenerator generator;

    std::shared_ptr<GeoJson> geoJson = std::make_shared<GeoJson>();
    const auto &type = geojson.at("type").get<std::string>();
    if (type == "Feature") {
        auto geometry = parseFeature(geojson, generator, stringTable);
        geoJson->geometries.emplace_back(std::move(geometry));
    } else if (type == "FeatureCollection") {
        const auto &features = geojson.at("features");
        checkIsArray(features, "features");
        for (const auto &feature : features) {
            // Keep going even if there are malformed features.
            try {
                auto geometry = parseCollectionFeature(feature, generator, stringTable);
                geoJson->geometries.emplace_back(std::move(geometry));
            } catch (nlohmann::json::exception &ex) {
                LogError << "Geojson feature is not valid: " <<= ex.what();
            }
        }
    } else {
        // Attempt to parse as a Geometry Object (without properties)
        auto [geometry, geomType] = parseGeometry(geojson);
        geometry->featureContext = std::make_shared<FeatureContext>(geomType, FeatureContext::mapType(), generator.generateId());
        geoJson->geometries.emplace_back(std::move(geometry));
    }
    geoJson->hasOnlyPoints = std::all_of(geoJson->geometries.begin(), geoJson->geometries.end(),
                                         [](auto &geo) { return geo->featureContext->geomType == vtzero::GeomType::POINT; });

    return geoJson;
}

namespace {
// Reuse the bundled JSON DOM builder, releasing each feature as soon as it is decoded.
// SAX dispatch avoids the per-token std::function/keep-stack overhead of the DOM callback parser.
class GeoJsonFeatureStream final : public nlohmann::detail::json_sax_dom_parser<nlohmann::json> {
    using Base = nlohmann::detail::json_sax_dom_parser<nlohmann::json>;
    nlohmann::json &document;
    StringInterner &stringTable;
    IDGenerator generator;
    size_t depth = 0;
    bool rootFeaturesKey = false;
    nlohmann::json *features = nullptr;

    bool finish(bool result) {
        if (features && depth == 2) {
            try {
                geometries.push_back(parseCollectionFeature(features->back(), generator, stringTable));
            } catch (const nlohmann::json::exception &ex) {
                errors.emplace_back(ex.what());
            }
            features->clear();
        }
        return result;
    }

public:
    std::vector<std::shared_ptr<GeoJsonGeometry>> geometries;
    std::vector<std::string> errors;

    GeoJsonFeatureStream(nlohmann::json &document, StringInterner &stringTable)
        : Base(document), document(document), stringTable(stringTable) {}

    bool null() { return finish(Base::null()); }
    bool boolean(bool value) { return finish(Base::boolean(value)); }
    bool number_integer(number_integer_t value) { return finish(Base::number_integer(value)); }
    bool number_unsigned(number_unsigned_t value) { return finish(Base::number_unsigned(value)); }
    bool number_float(number_float_t value, const string_t &text) { return finish(Base::number_float(value, text)); }
    bool string(string_t &value) { return finish(Base::string(value)); }
    bool binary(binary_t &value) { return finish(Base::binary(value)); }

    bool key(string_t &value) {
        if (depth == 1) {
            rootFeaturesKey = value == "features";
            if (rootFeaturesKey) {
                // JSON duplicate keys keep the last value, including its decoded features/errors.
                geometries.clear();
                errors.clear();
            }
        }
        return Base::key(value);
    }

    bool start_object(size_t size) {
        ++depth;
        return Base::start_object(size);
    }
    bool end_object() {
        const bool result = Base::end_object();
        --depth;
        return finish(result);
    }
    bool start_array(size_t size) {
        const bool result = Base::start_array(size);
        if (++depth == 2 && rootFeaturesKey) features = &document["features"];
        return result;
    }
    bool end_array() {
        const bool result = Base::end_array();
        if (--depth < 2) features = nullptr;
        return finish(result);
    }
};
}

std::shared_ptr<GeoJson> GeoJsonParser::getGeoJsonFromString(std::string_view input, StringInterner &stringTable) {
    nlohmann::json document;
    GeoJsonFeatureStream parser(document, stringTable);
    nlohmann::json::sax_parse(input.begin(), input.end(), &parser, nlohmann::json::input_format_t::json, true, true);
    // Validate the root through the existing path, including standalone Feature/Geometry objects.
    // Deferring errors until here preserves behavior for malformed documents and arbitrary key order.
    auto result = getGeoJson(document, stringTable);
    if (document.at("type") == "FeatureCollection") {
        result->geometries = std::move(parser.geometries);
        result->hasOnlyPoints = std::all_of(result->geometries.begin(), result->geometries.end(),
            [](const auto &geometry) { return geometry->featureContext->geomType == vtzero::GeomType::POINT; });
        for (const auto &error : parser.errors) LogError << "Geojson feature is not valid: " <<= error;
    }
    return result;
}

std::vector<::GeoJsonPoint> GeoJsonParser::getPointsWithProperties(const nlohmann::json &geojson) {
    std::vector<::GeoJsonPoint> points;
    if (geojson.at("type") != "FeatureCollection") {
        return points;
    }
    const nlohmann::json j_null;
    const auto &features = geojson.at("features");
    checkIsArray(features, "features");
    for (const auto &feature : features) {
        try {
            const auto &geometry = feature.at("geometry");
            if (geometry.at("type") != "Point") {
                continue;
            }
            if (!feature.contains("id") || !feature["id"].is_string()) {
                continue;
            }
            const auto &coordinates = geometry.at("coordinates");
            const auto &properties = feature.contains("properties") ? feature["properties"] : j_null;
            points.emplace_back(getPoint(coordinates), getFeatureInfo(properties, feature["id"].get<std::string>()));
        } catch (nlohmann::json::exception &ex) {
            LogError << "Geojson feature is not valid:" <<= ex.what();
        }
    }

    return points;
}

std::vector<::GeoJsonLine> GeoJsonParser::getLinesWithProperties(const nlohmann::json &geojson) {
    std::vector<::GeoJsonLine> lines;
    if (geojson.at("type") != "FeatureCollection") {
        return lines;
    }
    const nlohmann::json j_null;
    const auto &features = geojson.at("features");
    checkIsArray(features, "features");
    for (const auto &feature : features) {
        try {
            const auto &geometry = feature.at("geometry");
            if (geometry.at("type") != "LineString") {
                continue;
            }
            if (!feature.contains("id") || !feature["id"].is_string()) {
                continue;
            }
            std::vector<Coord> lineCoords;
            for (const auto &coord : geometry.at("coordinates")) {
                lineCoords.emplace_back(parseCoordinate(coord));
            }
            const auto &properties = feature.contains("properties") ? feature["properties"] : j_null;
            lines.emplace_back(lineCoords, getFeatureInfo(properties, feature["id"].get<std::string>()));
        } catch (nlohmann::json::exception &ex) {
            LogError << "Geojson feature is not valid:" <<= ex.what();
        }
    }

    return lines;
}
