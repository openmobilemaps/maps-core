/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 * SPDX-License-Identifier: MPL-2.0
 */
#include "GeobufParser.h"
#include "Logger.h"
#include "CoordinateSystemIdentifiers.h"
#include "IDGenerator.h"
#include "json.h"
#include <array>
#include <cmath>
#include <limits>
#include <protozero/pbf_reader.hpp>
#include <stdexcept>

namespace {
// Iterate packed coordinates in place, including split repeated fields.
class Coordinates {
    protozero::pbf_reader reader;
    using Range = decltype(reader.get_packed_sint64());
    Range values;
public:
    explicit Coordinates(protozero::pbf_reader reader) : reader(reader) {}
    bool empty() {
        while (values.empty()) {
            if (!reader.next(3)) return true;
            if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                throw std::runtime_error("Invalid Geobuf: unexpected wire type");
            }
            values = reader.get_packed_sint64();
        }
        return false;
    }
    int64_t next() {
        if (empty()) {
            throw std::runtime_error("Invalid Geobuf: truncated coordinate tuple");
        }
        const auto value = values.front();
        values.drop_front();
        return value;
    }
};

ValueVariant readValue(protozero::pbf_reader reader) {
    ValueVariant value = std::monostate{};
    while (reader.next()) {
        switch (reader.tag()) {
        case 1:
            if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                throw std::runtime_error("Invalid Geobuf: unexpected wire type");
            }
            value = reader.get_string();
            break;
        case 2:
            if (reader.wire_type() != protozero::pbf_wire_type::fixed64) {
                throw std::runtime_error("Invalid Geobuf: unexpected wire type");
            }
            value = static_cast<double>(static_cast<float>(reader.get_double()));
            break;
        case 3:
        case 4: {
            if (reader.wire_type() != protozero::pbf_wire_type::varint) {
                throw std::runtime_error("Invalid Geobuf: unexpected wire type");
            }
            const bool negative = reader.tag() == 4;
            const auto magnitude = reader.get_uint64();
            const auto maximum = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
            if (magnitude > maximum + (negative ? 1u : 0u)) {
                throw std::runtime_error("Invalid Geobuf: property integer overflow");
            }
            value = negative ? (magnitude == maximum + 1 ? std::numeric_limits<int64_t>::min()
                                                       : -static_cast<int64_t>(magnitude))
                             : static_cast<int64_t>(magnitude);
            break;
        }
        case 5:
            if (reader.wire_type() != protozero::pbf_wire_type::varint) {
                throw std::runtime_error("Invalid Geobuf: unexpected wire type");
            }
            value = reader.get_bool();
            break;
        case 6: {
            if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                throw std::runtime_error("Invalid Geobuf: unexpected wire type");
            }
            auto text = reader.get_view();
            const auto json = nlohmann::json::parse(text.data(), text.data() + text.size());
            value = std::monostate{};
            if (json.is_string()) value = json.get<std::string>();
            else if (json.is_number_integer()) value = json.get<int64_t>();
            else if (json.is_number_float()) value = static_cast<double>(json.get<float>());
            else if (json.is_boolean()) value = json.get<bool>();
            else if (json.is_array() && !json.empty()) {
                if (json.front().is_number()) value = json.get<std::vector<float>>();
                else if (json.front().is_string()) value = json.get<std::vector<std::string>>();
            }
            break;
        }
        default: reader.skip();
        }
    }
    return value;
}

class Decoder {
    StringInterner &strings;
    std::vector<InternedString> keys;
    uint32_t dimensions = 2;
    double scale = 1e-6;
    IDGenerator ids;

    FeatureContext::mapType decodeProperties(const std::vector<uint32_t> &indexes, const std::vector<ValueVariant> &values) {
        if (indexes.size() % 2 != 0) {
            throw std::runtime_error("Invalid Geobuf: odd property index count");
        }
        FeatureContext::mapType output;
        for (size_t i = 0; i < indexes.size(); i += 2) {
            const auto key = indexes[i];
            const auto value = indexes[i + 1];
            if (key >= keys.size() || value >= values.size()) {
                throw std::runtime_error("Invalid Geobuf: property index out of bounds");
            }
            if (!std::holds_alternative<std::monostate>(values[value])) {
                // Repeated property keys have the same last-value behavior as JSON objects.
                auto found = std::find_if(output.begin(), output.end(), [&](const auto &p) { return p.first == keys[key]; });
                if (found == output.end()) output.emplace_back(keys[key], values[value]);
                else found->second = values[value];
            }
        }
        return output;
    }

    std::pair<std::shared_ptr<GeoJsonGeometry>, vtzero::GeomType> geometry(protozero::pbf_reader reader) {
        const auto coordinateReader = reader;
        uint32_t type = 0;
        bool hasType = false;
        std::vector<uint32_t> lengths;
        size_t coordinateBytes = 0;
        while (reader.next()) {
            switch (reader.tag()) {
            case 1:
                if (reader.wire_type() != protozero::pbf_wire_type::varint) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                type = reader.get_uint32();
                hasType = true;
                break;
            case 2: {
                if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                for (auto value : reader.get_packed_uint32()) lengths.push_back(value);
                break;
            }
            case 3:
                if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                coordinateBytes += reader.get_view().size();
                break;
            default: reader.skip();
            }
        }
        if (!hasType || type > 5) {
            throw std::runtime_error("Invalid Geobuf: unsupported geometry type (GeometryCollection is not supported)");
        }
        if (dimensions == 1 || (dimensions == 0 && coordinateBytes != 0)) {
            throw std::runtime_error("Invalid Geobuf: geometry dimensions must be at least 2 unless coordinates are empty");
        }
        const auto coordinateDimensions = dimensions == 0 ? 2u : dimensions;
        Coordinates coords(coordinateReader);
        auto result = std::make_shared<GeoJsonGeometry>();
        const auto geomType = type <= 1 ? vtzero::GeomType::POINT : type <= 3 ? vtzero::GeomType::LINESTRING : vtzero::GeomType::POLYGON;

        auto readCoordinates = [&](std::optional<uint32_t> count, bool closed) {
            std::vector<Coord> points;
            // Each component needs at least one byte; never allocate from an unchecked length.
            if (count) {
                if (*count > coordinateBytes / coordinateDimensions) {
                    throw std::runtime_error("Invalid Geobuf: coordinate length out of bounds");
                }
                points.reserve(static_cast<size_t>(*count) + (closed && *count > 0));
            }
            std::array<int64_t, 2> previous{};
            while (count ? points.size() < *count : !coords.empty()) {
                for (uint32_t d = 0; d < coordinateDimensions; ++d) {
                    const auto delta = coords.next();
                    if (d < previous.size()) {
                        if (delta >= 0 ? previous[d] > std::numeric_limits<int64_t>::max() - delta : previous[d] < std::numeric_limits<int64_t>::min() - delta) {
                            throw std::runtime_error("Invalid Geobuf: coordinate delta overflow");
                        }
                        previous[d] += delta;
                    }
                }
                // GeoJSON map sources use XY; extra components are consumed, as in the JSON parser.
                points.emplace_back(CoordinateSystemIdentifiers::EPSG4326(), previous[0] * scale, previous[1] * scale, 0.0);
            }
            if (closed && !points.empty()) points.push_back(points.front());
            return points;
        };

        if (type == 0) {
            if (!lengths.empty()) {
                throw std::runtime_error("Invalid Geobuf: Point has lengths");
            }
            result->coordinates.push_back(readCoordinates(1, false));
        } else if (type == 1) {
            if (!lengths.empty()) {
                throw std::runtime_error("Invalid Geobuf: MultiPoint has lengths");
            }
            auto points = readCoordinates(std::nullopt, false);
            result->coordinates.reserve(points.size());
            for (auto &point : points) result->coordinates.push_back({std::move(point)});
        } else if (type == 2) {
            if (!lengths.empty()) {
                throw std::runtime_error("Invalid Geobuf: LineString has lengths");
            }
            result->coordinates.push_back(readCoordinates(std::nullopt, false));
        } else if (type == 3 || type == 4) {
            if (lengths.empty()) result->coordinates.push_back(readCoordinates(std::nullopt, type == 4));
            else for (auto count : lengths) result->coordinates.push_back(readCoordinates(count, type == 4));
            if (type == 4) {
                std::vector<std::vector<Coord>> holes;
                for (size_t i = 1; i < result->coordinates.size(); ++i) holes.push_back(std::move(result->coordinates[i]));
                result->coordinates.resize(1);
                result->holes.push_back(std::move(holes));
            }
        } else if (lengths.empty()) {
            result->coordinates.push_back(readCoordinates(std::nullopt, true));
            result->holes.emplace_back();
        } else {
            size_t index = 1;
            if (lengths[0] > lengths.size() - 1) {
                throw std::runtime_error("Invalid Geobuf: polygon count out of bounds");
            }
            for (uint32_t p = 0; p < lengths[0]; ++p) {
                if (index >= lengths.size()) {
                    throw std::runtime_error("Invalid Geobuf: missing ring count");
                }
                const auto rings = lengths[index++];
                if (rings == 0 || rings > lengths.size() - index) {
                    throw std::runtime_error("Invalid Geobuf: ring count out of bounds");
                }
                result->coordinates.push_back(readCoordinates(lengths[index++], true));
                result->holes.emplace_back();
                for (uint32_t r = 1; r < rings; ++r) result->holes.back().push_back(readCoordinates(lengths[index++], true));
            }
            if (index != lengths.size()) {
                throw std::runtime_error("Invalid Geobuf: unused lengths");
            }
        }
        if (!coords.empty()) {
            throw std::runtime_error("Invalid Geobuf: unused coordinates");
        }
        return {result, geomType};
    }

    std::shared_ptr<GeoJsonGeometry> feature(protozero::pbf_reader reader) {
        std::optional<protozero::pbf_reader> geometryReader;
        std::vector<uint32_t> propertyIndexes;
        std::vector<ValueVariant> values;
        std::optional<std::string> stringId;
        std::optional<int64_t> numberId;
        while (reader.next()) {
            switch (reader.tag()) {
            case 1:
                if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                geometryReader = reader.get_message();
                break;
            case 11:
                if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                stringId = reader.get_string();
                numberId.reset();
                break;
            case 12:
                if (reader.wire_type() != protozero::pbf_wire_type::varint) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                numberId = reader.get_sint64();
                stringId.reset();
                break;
            case 13:
                if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                values.push_back(readValue(reader.get_message()));
                break;
            case 14:
                if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                for (auto value : reader.get_packed_uint32()) propertyIndexes.push_back(value);
                break;
            default: reader.skip();
            }
        }
        auto props = decodeProperties(propertyIndexes, values);
        if (!geometryReader) return nullptr; // Null geometries are not renderable.
        auto [result, type] = geometry(*geometryReader);
        auto &context = result->featureContext;
        if (stringId) context = std::make_shared<FeatureContext>(type, std::move(props), *stringId);
        else if (numberId && *numberId >= 0) context = std::make_shared<FeatureContext>(type, std::move(props), static_cast<uint64_t>(*numberId));
        else context = std::make_shared<FeatureContext>(type, std::move(props), ids.generateId());
        return result;
    }

public:
    explicit Decoder(StringInterner &strings) : strings(strings) {}

    std::shared_ptr<GeoJson> decode(std::span<const std::byte> bytes) {
        if (bytes.empty()) {
            throw std::runtime_error("Invalid Geobuf: empty payload");
        }
        protozero::pbf_reader reader(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        std::optional<protozero::pbf_reader> payload;
        uint32_t rootType = 0;
        // Read metadata first so protobuf field order does not affect geometry or property decoding.
        while (reader.next()) {
            switch (reader.tag()) {
            case 1:
                if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                keys.push_back(strings.add(reader.get_string()));
                break;
            case 2:
                if (reader.wire_type() != protozero::pbf_wire_type::varint) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                dimensions = reader.get_uint32();
                break;
            case 3: {
                if (reader.wire_type() != protozero::pbf_wire_type::varint) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                const auto precision = reader.get_uint32();
                if (precision > 18) {
                    throw std::runtime_error("Invalid Geobuf: precision exceeds int64 coordinate range");
                }
                scale = std::pow(10.0, -static_cast<double>(precision));
                break;
            }
            case 4:
            case 5:
            case 6:
                if (reader.wire_type() != protozero::pbf_wire_type::length_delimited) {
                    throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                }
                rootType = reader.tag();
                payload = reader.get_message();
                break;
            default: reader.skip();
            }
        }
        if (!payload) {
            throw std::runtime_error("Invalid Geobuf: missing data payload");
        }
        auto result = std::make_shared<GeoJson>();
        if (rootType == 4) {
            while (payload->next()) {
                if (payload->tag() == 1) {
                    if (payload->wire_type() != protozero::pbf_wire_type::length_delimited) {
                        throw std::runtime_error("Invalid Geobuf: unexpected wire type");
                    }
                    // Read the message boundary outside recovery; only errors within a feature are skippable.
                    auto message = payload->get_message();
                    try {
                        if (auto item = feature(message)) result->geometries.push_back(std::move(item));
                    } catch (const protozero::exception &ex) {
                        LogError << "Geobuf feature is not valid: " <<= ex.what();
                    } catch (const nlohmann::json::exception &ex) {
                        LogError << "Geobuf feature is not valid: " <<= ex.what();
                    } catch (const std::runtime_error &ex) {
                        LogError << "Geobuf feature is not valid: " <<= ex.what();
                    }
                } else payload->skip();
            }
        } else {
            if (rootType == 5) {
                auto item = feature(*payload);
                if (!item) {
                    throw std::runtime_error("Invalid Geobuf: null standalone geometry");
                }
                result->geometries.push_back(std::move(item));
            } else {
                auto [item, type] = geometry(*payload);
                item->featureContext = std::make_shared<FeatureContext>(type, FeatureContext::mapType(), ids.generateId());
                result->geometries.push_back(std::move(item));
            }
        }
        result->hasOnlyPoints = std::all_of(result->geometries.begin(), result->geometries.end(), [](const auto &g) {
            return g->featureContext->geomType == vtzero::GeomType::POINT;
        });
        return result;
    }
};
}

std::shared_ptr<GeoJson> GeobufParser::getGeoJson(std::span<const std::byte> data, StringInterner &stringTable) {
    return Decoder(stringTable).decode(data);
}
