#pragma once

#include <algorithm>
#include <cmath>
#include "GeoJsonTypes.h"
#include "Vec2D.h"
#include "CoordinateConversionHelperInterface.h"

struct Tile: public GeoJSONTileInterface {
    std::vector<std::shared_ptr<GeoJsonGeometry>> features;
    uint32_t num_points = 0;
    uint32_t num_simplified = 0;

public:
    const std::vector<std::shared_ptr<GeoJsonGeometry>>& getFeatures() const override {
        return features;
    };
};

class InternalTile {
public:
    const uint32_t extent;
    const uint8_t z;
    const uint32_t x;
    const uint32_t y;

    const double z2;
    const double tolerance;
    const double sq_tolerance;

    std::vector<std::shared_ptr<GeoJsonGeometry>> source_features;
    Vec2D bboxMin = Vec2D(2.0, 1.0);
    Vec2D bboxMax = Vec2D(-1.0, 0.0);

    Tile tile;

    InternalTile(const std::vector<std::shared_ptr<GeoJsonGeometry>>& source,
                 const uint8_t z_,
                 const uint32_t x_,
                 const uint32_t y_,
                 const uint32_t extent_,
                 const double tolerance_)
    : extent(extent_),
    z(z_),
    x(x_),
    y(y_),
    z2(std::pow(2, z)),
    tolerance(tolerance_),
    sq_tolerance(tolerance_ * tolerance_) {

        pendingFeatures = source;
        for (const auto& feature : source) {
            // Index tiles need bounds and a point count, not a second set of transformed geometry.
            // Materialize render geometry only when the camera actually requests this tile.
            auto countPoints = [&](auto &points) {
                simplify(points, tolerance);
                tile.num_points += std::count_if(points.begin(), points.end(),
                                                [&](const Coord &point) { return point.z > sq_tolerance; });
            };
            for (auto &points : feature->coordinates) countPoints(points);
            for (auto &polygon : feature->holes) {
                for (auto &points : polygon) countPoints(points);
            }

            bboxMin.x = std::min(feature->bboxMin.x, bboxMin.x);
            bboxMin.y = std::min(feature->bboxMin.y, bboxMin.y);
            bboxMax.x = std::max(feature->bboxMax.x, bboxMax.x);
            bboxMax.y = std::max(feature->bboxMax.y, bboxMax.y);
        }
    }

    const Tile &computeTile() {
        if (!pendingFeatures.empty()) {
            tile.features.reserve(pendingFeatures.size());
            tile.num_points = 0;
            for (const auto &feature : pendingFeatures) addFeature(feature);
            std::vector<std::shared_ptr<GeoJsonGeometry>>().swap(pendingFeatures);
        }
        return tile;
    }

private:
    std::vector<std::shared_ptr<GeoJsonGeometry>> pendingFeatures;

    void addFeature(const std::shared_ptr<GeoJsonGeometry> &geometry) {
        uint32_t num_points = 0;

        std::shared_ptr<FeatureContext> featureContext = geometry->featureContext;
        std::vector<std::vector<::Coord>> coordinates;
        std::vector<std::vector<std::vector<::Coord>>> holes;

        size_t len = geometry->coordinates.size();

        coordinates.reserve(len);

        std::vector<std::vector<double>> progress;
        std::vector<size_t> coordIndices;
        coordIndices.reserve(len);

        for (size_t i = 0; i != len; i++) {
            std::vector<::Coord> temp;
            temp.reserve(geometry->coordinates.at(i).size());
            simplify(geometry->coordinates.at(i), tolerance);
            std::vector<double> metrics;
            size_t pointIndex = 0;
            for (const auto& point : geometry->coordinates.at(i)) {
                if (point.z > sq_tolerance) {
                    temp.push_back(transform(point));
                    if (!geometry->lineProgress.empty()) metrics.push_back(geometry->lineProgress[i][pointIndex]);
                }
                ++pointIndex;
            }

            if (!temp.empty()) {
                num_points += temp.size();
                coordinates.push_back(std::move(temp));
                coordIndices.push_back(i);
                if (!geometry->lineProgress.empty()) progress.push_back(std::move(metrics));
            }
        }

        holes.reserve(coordIndices.size());

        for (auto const &index: coordIndices) {
            std::vector<std::vector<::Coord>> temp;
            if (index >= geometry->holes.size()) {
                continue;
            }
            temp.reserve(geometry->holes.at(index).size());
            for (auto &points : geometry->holes.at(index)) {
                std::vector<::Coord> temp1;
                simplify(points, tolerance);
                temp1.reserve(points.size());
                for (const auto &point : points) {
                    if (point.z > sq_tolerance) {
                        temp1.push_back(transform(point));
                    }
                }
                num_points += temp1.size();
                temp.push_back(std::move(temp1));
            }
            holes.push_back(std::move(temp));
        }

        if (num_points != 0) {
            tile.num_points += num_points;
            tile.features.push_back(std::make_shared<GeoJsonGeometry>(featureContext, coordinates, holes));
            tile.features.back()->lineProgress = std::move(progress);
        }
    }

    Coord transform(const Coord& p) {
        const double scale = 20037508.34 * 2;
        const double x = p.x * scale - scale / 2.0;
        const double y = -p.y * scale + scale / 2.0;
        return Coord{CoordinateSystemIdentifiers::EPSG3857(), x, y, p.z};
    }
};
