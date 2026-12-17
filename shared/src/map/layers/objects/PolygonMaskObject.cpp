/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "PolygonMaskObject.h"
#include <cmath>
#include <algorithm>
#include "EarcutVec2D.h"
#include "PolygonHelper.h"
#include "RectCoord.h"
#include <unordered_map>

std::shared_ptr<PolygonMaskObjectInterface>
PolygonMaskObjectInterface::create(const std::shared_ptr<::GraphicsObjectFactoryInterface> &graphicsObjectFactory,
                                   const std::shared_ptr<::CoordinateConversionHelperInterface> &conversionHelper,
                                   bool is3D) {
    return std::make_shared<PolygonMaskObject>(graphicsObjectFactory, conversionHelper, is3D);
}

PolygonMaskObject::PolygonMaskObject(const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsObjectFactory,
                                     const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                                     bool is3D)
    : conversionHelper(conversionHelper)
    , hardwareTessellationSupported(graphicsObjectFactory->supportsHardwareTessellation())
    , is3D(is3D) {
    if (is3D && hardwareTessellationSupported) {
        polygon = graphicsObjectFactory->createPolygonMaskTessellated(is3D);
    } else {
        polygon = graphicsObjectFactory->createPolygonMask(is3D);
    }
}

void PolygonMaskObject::setPositions(const std::vector<Coord> &positions,
                                     const Vec3D & origin,
                                     const std::vector<std::vector<Coord>> &holes) {
    setPolygon({positions, holes}, origin, std::nullopt);
}

void PolygonMaskObject::setPolygon(const ::PolygonCoord &polygon,
                                   const Vec3D & origin, std::optional<float> subdivisionFactor) {
    setPolygons({polygon}, origin, subdivisionFactor);
}

void PolygonMaskObject::setPolygons(const std::vector<::PolygonCoord> &polygons,
                                    const Vec3D & origin,
                                    std::optional<float> subdivisionFactor) {
    std::vector<uint16_t> indices;
    std::vector<float> vertices;
    int32_t indexOffset = 0;

    std::vector<Vec2D> vecVertices;
    mapbox::detail::Earcut<int32_t> earcutter;

    for (auto const &polygon : polygons) {
        std::vector<std::vector<Vec2D>> renderCoords;
        std::vector<Vec2D> polygonCoords;
        for (const Coord &mapCoord : polygon.positions) {
            Coord renderCoord = conversionHelper->convertToRenderSystem(mapCoord);
            polygonCoords.push_back(Vec2D(renderCoord.x, renderCoord.y));
        }
        renderCoords.push_back(polygonCoords);

        for (const auto &hole : polygon.holes) {
            std::vector<::Vec2D> holeCoords;
            for (const Coord &coord : hole) {
                Coord renderCoord = conversionHelper->convertToRenderSystem(coord);
                holeCoords.push_back(Vec2D(renderCoord.x, renderCoord.y));
            }
            renderCoords.push_back(holeCoords);
        }
        earcutter(renderCoords);
        std::vector<int32_t> curIndices = std::move(earcutter.indices);

        for (auto const &index : curIndices) {
            indices.push_back(indexOffset + index);
        }

        for (auto const &list : renderCoords) {
            indexOffset += list.size();

            for (auto& i : list) {
                vecVertices.push_back(i);
            }
        }
    }
    
    if (!hardwareTessellationSupported && subdivisionFactor) {
        PolygonHelper::subdivision(vecVertices, indices, *subdivisionFactor);
    }
    // factors above the per-patch limit of 2^5: split the polygons on the CPU into 2^(factor - 5)
    // pieces per side of their extent, each tessellated with 2^5, like the patch grid of the tiles
    float hardwareFactor = subdivisionFactor.value_or(0.0f);
    if (hardwareTessellationSupported && subdivisionFactor && *subdivisionFactor > 5.0f && !vecVertices.empty()) {
        double minX = vecVertices.front().x, maxX = minX, minY = vecVertices.front().y, maxY = minY;
        for (const auto &v : vecVertices) {
            minX = std::min(minX, v.x); maxX = std::max(maxX, v.x);
            minY = std::min(minY, v.y); maxY = std::max(maxY, v.y);
        }
        const double pieces = std::pow(2.0, std::min(*subdivisionFactor, 9.0f) - 5.0f);
        const double maxSegmentLength = std::max(maxX - minX, maxY - minY) / pieces;
        if (maxSegmentLength > 0.0) {
            PolygonHelper::subdivision(vecVertices, indices, maxSegmentLength);
        }
        hardwareFactor = 5.0f;
    }
    
    for (const auto& v : vecVertices) {
        double rx = origin.x;
        double ry = origin.y;
        double rz = origin.z;

        double x = is3D ? (1.0 * sin(v.y) * cos(v.x) - rx) : v.x - rx ;
        double y = is3D ? (1.0 * cos(v.y) - ry) : v.y - ry;
        double z = is3D ? (-1.0 * sin(v.y) * sin(v.x) - rz) : 0.0;

        // Position
        vertices.push_back(x);
        vertices.push_back(y);
        vertices.push_back(z);
    #ifdef __APPLE__
        vertices.push_back(0.0f);
    #endif
        
        if (hardwareTessellationSupported && subdivisionFactor) {
            // Frame Coord
            vertices.push_back(v.x);
            vertices.push_back(v.y);
        }
    }

    auto attr = SharedBytes((int64_t)vertices.data(), (int32_t)vertices.size(), (int32_t)sizeof(float));
    auto ind = SharedBytes((int64_t)indices.data(), (int32_t)indices.size(), (int32_t)sizeof(uint16_t));
    polygon->setVertices(attr, ind, origin, is3D);
    
    if (hardwareTessellationSupported && subdivisionFactor) {
        polygon->setSubdivisionFactor((int32_t)hardwareFactor);
    }
}

void PolygonMaskObject::setTerrainDisplacement(bool enabled, float heightOffset) {
    if (appliedTerrainDisplacement && appliedTerrainDisplacement->first == enabled && appliedTerrainDisplacement->second == heightOffset) {
        return;
    }
    appliedTerrainDisplacement = std::make_pair(enabled, heightOffset);
    polygon->setTerrainDisplacement(enabled, heightOffset);
}

std::shared_ptr<Polygon2dInterface> PolygonMaskObject::getPolygonObject() { return polygon; }
