/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Line2dLayerObject.h"
#include "Tiled2dMapElevationProvider.h"
#include "Vec3D.h"
#include <cmath>
#include "LineGeometryBuilder.h"
#include "LineHelper.h"
#include "TessellationSettings.h"

#include "TrigonometryLUT.h"

namespace {
bool sameTerrainTiles(const std::vector<ElevationTileReference> &a, const std::vector<ElevationTileReference> &b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const auto &x, const auto &y) {
        return x.cpuGrid == y.cpuGrid && x.tileBounds == y.tileBounds;
    });
}
}

Line2dLayerObject::Line2dLayerObject(const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                                     const std::shared_ptr<LineGroup2dInterface> &line,
                                     const std::shared_ptr<LineGroupShaderInterface> &shader,
                                     bool is3d)
    : conversionHelper(conversionHelper)
    , line(line)
    , shader(shader)
, style(ColorStateList(Color(0.0f,0.0f,0.0f,0.0f), Color(0.0f,0.0f,0.0f,0.0f)),
        ColorStateList(Color(0.0f,0.0f,0.0f,0.0f), Color(0.0f,0.0f,0.0f,0.0f)),
        0.0,
        0.0,
        SizeType::SCREEN_PIXEL,
        0.0,
        0.0,
        std::vector<float>(),
        0,
        0,
        LineCapType::BUTT,
        LineJoinType::MITER,
        0.0,
        false,
        1.0)
    , highlighted(false)
    , is3d(is3d)
{
    renderConfig = {std::make_shared<RenderConfig>(line->asGraphicsObject(), 0)};
}

Line2dLayerObject::~Line2dLayerObject() = default;

void Line2dLayerObject::setPositions(const std::vector<Coord> &positions) {
    setPositions(positions, std::vector<ElevationTileReference>{});
}

void Line2dLayerObject::update() {}

std::vector<std::shared_ptr<RenderConfigInterface>> Line2dLayerObject::getRenderConfig() { return renderConfig; }

void Line2dLayerObject::setPositions(const std::vector<Coord> &positions, const std::vector<ElevationTileReference> &elevationTiles) {
    sourcePositions = positions;
    terrainPositions.clear();
    terrainCoverage.clear();
    terrainTiles.reset();
    if (!is3d) {
        rebuildPositions(positions, {});
        return;
    }
    for (const auto &position : positions) {
        auto point = conversionHelper->convertToRenderSystem(position);
        if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
            sourcePositions.clear();
            terrainPositions.clear();
            updateTerrain({});
            return;
        }
        if (!terrainPositions.empty()) {
            point.x = terrainPositions.back().x + std::remainder(point.x - terrainPositions.back().x, 2.0 * M_PI);
            terrainBounds[0] = std::min(terrainBounds[0], point.x);
            terrainBounds[1] = std::min(terrainBounds[1], point.y);
            terrainBounds[2] = std::max(terrainBounds[2], point.x);
            terrainBounds[3] = std::max(terrainBounds[3], point.y);
        } else {
            terrainBounds = {point.x, point.y, point.x, point.y};
        }
        terrainPositions.push_back(point);
    }
    updateTerrain(elevationTiles);
}

void Line2dLayerObject::updateTerrain(const std::vector<ElevationTileReference> &elevationTiles) {
    std::vector<ElevationTileReference> relevant;
    std::map<std::array<double, 4>, bool> coverage;
    if (!is3d) return;
    if (!sameTerrainTiles(terrainSnapshot, elevationTiles)) {
        terrainSnapshot = elevationTiles;
        maxTerrainHeight = 0;
        for (const auto &tile : terrainSnapshot) {
            if (!tile.cpuGrid || !tile.cpuGrid->valid()) continue;
            maxTerrainHeight = std::max(maxTerrainHeight, tile.cpuGrid->absoluteHeightBound());
        }
        terrainCoverage.clear();
    }
    double latitudePadding = 0, longitudePadding = 0;
    if (terrainView && DISPLACED_LINE_SUBDIVISION_FACTOR > 0 && !terrainPositions.empty()) {
        // Bound perspective width over the whole route, including intermediate
        // stations and elevation. |w| is linear in Cartesian position. A sphere
        // cap around the first point bounds every unwrapped lon/lat segment.
        const auto &first = terrainPositions.front();
        double minRadius = first.z, maxRadius = first.z;
        for (const auto &point : terrainPositions) {
            minRadius = std::min(minRadius, point.z);
            maxRadius = std::max(maxRadius, point.z);
        }
        const Vec3D center(first.z * std::sin(first.y) * std::cos(first.x), first.z * std::cos(first.y),
                           -first.z * std::sin(first.y) * std::sin(first.x));
        const double span = terrainBounds[2] - terrainBounds[0] + terrainBounds[3] - terrainBounds[1];
        const double radius = maxRadius * std::min(2.0, span) + maxRadius - minRadius + maxTerrainHeight;
        const auto &v = *terrainView;
        const auto &m = v.vp;
        const Vec3D wAxis(m[3], m[7], m[11]);
        const double maxW = std::abs(Vec3DHelper::dotProduct(wAxis, center - v.origin) + m[15]) +
                            Vec3DHelper::length(wAxis) * radius;
        const double focal = std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
        const double units = 2 * maxW / std::max(focal * v.viewportHeight, 1e-9);
        const double pixel = units > 0 ? units * std::sqrt(std::clamp(v.scalingFactor / units, 0.0, 1.0)) : 0;
        const double width = style.gapWidth > 0 ? style.gapWidth + 2 * style.width : style.width;
        // Each packed extrusion/offset component is bounded by 2, including
        // miters and square caps. Include the un-clamped sampling footprint.
        const double reach = std::sqrt(12.0) * pixel *
                             (std::abs(width) * .5 + std::max(1.0f, style.blur) + std::abs(style.offset));
        latitudePadding = minRadius > reach ? std::asin(reach / minRadius) : M_PI;
        const double poleDistance = std::min(terrainBounds[1] + M_PI, -terrainBounds[3]);
        longitudePadding = latitudePadding < poleDistance ?
            std::asin(std::min(1.0, std::sin(latitudePadding) / std::sin(poleDistance))) : M_PI;
    }
    for (const auto &tile : terrainSnapshot) {
        if (terrainPositions.empty()) break;
        if (!tile.cpuGrid || !tile.cpuGrid->valid()) continue;
        const auto bounds = conversionHelper->convertRectToRenderSystem(tile.tileBounds);
        const std::array<double, 4> key{bounds.topLeft.x, bounds.topLeft.y, bounds.bottomRight.x, bounds.bottomRight.y};
        if (!std::all_of(key.begin(), key.end(), [](double value) { return std::isfinite(value); }) ||
            key[0] == key[2] || key[1] == key[3]) continue;
        const auto cached = terrainCoverage.find(key);
        bool intersects = cached != terrainCoverage.end() && cached->second;
        if (cached == terrainCoverage.end()) {
            // Match the inclusive sampling tolerance in drapePolyline.
            const double dx = std::abs(key[2] - key[0]) * 1e-9 + longitudePadding;
            const double dy = std::abs(key[3] - key[1]) * 1e-9 + latitudePadding;
            const double left = std::min(key[0], key[2]) - dx, right = std::max(key[0], key[2]) + dx;
            const double bottom = std::min(key[1], key[3]) - dy, top = std::max(key[1], key[3]) + dy;
            // Check every periodic copy intersecting the unwrapped route's bounds.
            const double first = std::ceil((terrainBounds[0] - right) / (2.0 * M_PI));
            const double last = std::floor((terrainBounds[2] - left) / (2.0 * M_PI));
            if (bottom <= terrainBounds[3] && top >= terrainBounds[1]) {
                for (double wrap = first; wrap <= last && !intersects; ++wrap) {
                    const double offset = wrap * 2.0 * M_PI;
                    for (size_t i = 0; i < terrainPositions.size() && !intersects; ++i) {
                        const auto &a = terrainPositions[i == 0 ? 0 : i - 1];
                        const auto &b = terrainPositions[i];
                        double enter = 0.0, leave = 1.0;
                        auto clip = [&](double start, double delta, double low, double high) {
                            if (delta == 0.0) return start >= low && start <= high;
                            double lo = (low - start) / delta, hi = (high - start) / delta;
                            if (lo > hi) std::swap(lo, hi);
                            enter = std::max(enter, lo);
                            leave = std::min(leave, hi);
                            return enter <= leave;
                        };
                        intersects = clip(a.x, b.x - a.x, left + offset, right + offset) &&
                                     clip(a.y, b.y - a.y, bottom, top);
                    }
                }
            }
        }
        coverage.emplace(key, intersects);
        if (intersects) relevant.push_back(tile);
    }
    terrainCoverage = std::move(coverage);
    // Grid identity, bounds and ordering determine samples; texture/fade changes do not.
    if (terrainTiles && sameTerrainTiles(*terrainTiles, relevant)) return;
    terrainTiles = relevant;
    rebuildPositions(sourcePositions, relevant);
}

void Line2dLayerObject::rebuildPositions(const std::vector<Coord> &positions, const std::vector<ElevationTileReference> &elevationTiles) {
    terrainMesh = {};
    const bool draped = is3d && !elevationTiles.empty();
    line->setTerrainDraped(draped);
    if (positions.empty()) {
        setPositions(positions, Vec3D(0.0, 0.0, 0.0));
        return;
    }

    // Somewhat arbitrarily pick first line point as origin.
    Vec3D renderOrigin = Vec3DHelper::toVec(conversionHelper->convertToRenderSystem(positions.front()));
    // Normalize after conversion: unit-sphere input stores radius, not altitude, in z.
    renderOrigin.z = is3d ? 1.0 : 0.0;
    if (is3d) {
        const double sinX = std::sin(renderOrigin.x), cosX = std::cos(renderOrigin.x);
        const double sinY = std::sin(renderOrigin.y), cosY = std::cos(renderOrigin.y);
        
        double x =  renderOrigin.z * sinY * cosX;
        double y =  renderOrigin.z * cosY;
        double z = -renderOrigin.z * sinY * sinX;
        renderOrigin = Vec3D(x, y, z);
    }

    const bool widthDraped = draped && terrainView && DISPLACED_LINE_SUBDIVISION_FACTOR > 0;
    setPositions(draped ? LineHelper::drapePolyline(positions, elevationTiles, conversionHelper, !widthDraped) : positions, renderOrigin);
}

void Line2dLayerObject::setPositions(const std::vector<Coord> &positions, const Vec3D & origin) {
    std::vector<Vec3D> renderCoords;
    for (auto const &mapCoord : positions) {
        const Coord renderCoord = conversionHelper->convertToRenderSystem(mapCoord);
        if (is3d) {
            double sinX, sinY, cosX, cosY;
            lut::sincos(renderCoord.x, sinX, cosX);
            lut::sincos(renderCoord.y, sinY, cosY);
            renderCoords.push_back(Vec3D(renderCoord.z * sinY * cosX - origin.x, renderCoord.z * cosY - origin.y,
                                         -renderCoord.z * sinY * sinX - origin.z));
        } else {
            renderCoords.push_back(Vec3D(renderCoord.x - origin.x, renderCoord.y - origin.y, 0.0));
        }
    }

    if (is3d) {
        const bool widthDraped = terrainView && terrainTiles && !terrainTiles->empty() && DISPLACED_LINE_SUBDIVISION_FACTOR > 0;
        std::vector<std::vector<float>> lengthPrefixes;
        if (widthDraped) {
            const LineTerrainSampler terrain(*terrainTiles, conversionHelper);
            auto &lengths = lengthPrefixes.emplace_back();
            lengths.reserve(renderCoords.size());
            Vec3D previous(0, 0, 0);
            float length = 0;
            for (const auto &point : renderCoords) {
                const auto absolute = point + origin;
                const auto elevated = Vec3DHelper::normalize(absolute) *
                    (Vec3DHelper::length(absolute) + terrain.height(absolute));
                if (!lengths.empty()) length += static_cast<float>(Vec3DHelper::length(elevated - previous));
                lengths.push_back(length);
                previous = elevated;
            }
        }
        auto mesh = LineGeometryBuilder::buildMesh<PackedLineVertex3d>(
            {std::make_tuple(renderCoords, 0)}, origin, style.lineCap, style.lineJoin, true, style.dotted, style.offset,
            widthDraped ? &lengthPrefixes : nullptr);
        if (widthDraped) {
            LineGeometryBuilder::subdivide(mesh, origin, DISPLACED_LINE_SUBDIVISION_FACTOR);
            terrainMesh = std::move(mesh);
            terrainMeshOrigin = origin;
            uploadTerrainMesh();
        } else {
            LineGeometryBuilder::upload(line, std::move(mesh), origin, true);
        }
    } else {
        LineGeometryBuilder::buildLines<PackedLineVertex>(line, {std::make_tuple(renderCoords, 0)}, origin, style.lineCap, style.lineJoin, false, style.dotted, style.offset);
    }
}

bool Line2dLayerObject::updateTerrainView(const LineTerrainView &view) {
    if (!is3d || DISPLACED_LINE_SUBDIVISION_FACTOR == 0 || view.viewportHeight <= 0 || !std::isfinite(view.viewportHeight) ||
        view.scalingFactor <= 0 || !std::isfinite(view.scalingFactor) ||
        !std::isfinite(view.origin.x) || !std::isfinite(view.origin.y) || !std::isfinite(view.origin.z) ||
        !std::all_of(view.vp.begin(), view.vp.end(), [](float value) { return std::isfinite(value); }) ||
        (view.vp[1] == 0 && view.vp[5] == 0 && view.vp[9] == 0)) return false;
    if (terrainView && *terrainView == view) return false;
    const bool firstView = !terrainView;
    terrainView = view;
    if (sourcePositions.empty()) return firstView;
    terrainCoverage.clear();
    const auto previousTiles = terrainTiles;
    if (firstView) terrainTiles.reset();
    updateTerrain(terrainSnapshot);
    if (!firstView && previousTiles && terrainTiles && sameTerrainTiles(*previousTiles, *terrainTiles) &&
        !terrainMesh.vertices.empty()) {
        uploadTerrainMesh();
    }
    return firstView;
}

void Line2dLayerObject::uploadTerrainMesh() {
    auto mesh = terrainMesh;
    drapeLineMesh(mesh, terrainMeshOrigin, style, *terrainView, LineTerrainSampler(*terrainTiles, conversionHelper));
    LineGeometryBuilder::upload(line, std::move(mesh), terrainMeshOrigin, true);
}

void Line2dLayerObject::setStyle(const LineStyle &style_) {
    const int previousOffsetDirection = (style.offset > 0.0f) - (style.offset < 0.0f);
    const int offsetDirection = (style_.offset > 0.0f) - (style_.offset < 0.0f);
    const bool footprintChanged = style.width != style_.width || style.gapWidth != style_.gapWidth ||
                                  style.blur != style_.blur || style.offset != style_.offset;
    style = style_;
    if (is3d && terrainView && !sourcePositions.empty() && (footprintChanged || !terrainMesh.vertices.empty())) {
        terrainCoverage.clear();
        terrainTiles.reset();
        updateTerrain(terrainSnapshot);
    } else if (previousOffsetDirection != offsetDirection && !sourcePositions.empty()) {
        rebuildPositions(sourcePositions, terrainTiles.value_or(std::vector<ElevationTileReference>{}));
    }
    setStyle(style, highlighted);
}

void Line2dLayerObject::setHighlighted(bool highlighted_) {
    if (highlighted != highlighted_) {
        highlighted = highlighted_;
        setStyle(style, highlighted);
    }
}

void Line2dLayerObject::setStyle(const LineStyle &style, bool highlighted) {
    ShaderLineStyle s = {0};

    s.colorR = toHalfFloat(highlighted ? style.color.highlighted.r : style.color.normal.r);
    s.colorG = toHalfFloat(highlighted ? style.color.highlighted.g : style.color.normal.g);
    s.colorB =  toHalfFloat(highlighted ? style.color.highlighted.b : style.color.normal.b);
    s.colorA = toHalfFloat(highlighted ? style.color.highlighted.a : style.color.normal.a);

    s.gapColorR = toHalfFloat(highlighted ? style.gapColor.highlighted.r : style.gapColor.normal.r);
    s.gapColorG = toHalfFloat(highlighted ? style.gapColor.highlighted.g : style.gapColor.normal.g);
    s.gapColorB =  toHalfFloat(highlighted ? style.gapColor.highlighted.b : style.gapColor.normal.b);
    s.gapColorA = toHalfFloat(highlighted ? style.gapColor.highlighted.a : style.gapColor.normal.a);

    s.opacity = toHalfFloat(style.opacity);
    s.blur = toHalfFloat(style.blur);

    s.width = toHalfFloat(style.width);
    s.dashWidth = s.width;
    s.renderedWidth = toHalfFloat(style.gapWidth > 0.0f ? style.gapWidth + 2.0f * style.width : style.width);

    // dashes
    auto dashArray = style.dashArray;
    auto dn = dashArray.size();
    s.numDashValue = toHalfFloat(dn);

    float dashValue0 = (dn > 0 ? dashArray[0] : 0.0);
    float dashValue1 = ((dn > 1 ? dashArray[1] : 0.0) + dashValue0);
    float dashValue2 = ((dn > 2 ? dashArray[2] : 0.0) + dashValue1);
    float dashValue3 = ((dn > 3 ? dashArray[3] : 0.0) + dashValue2);

    s.dashValue0 = toHalfFloat(dashValue0);
    s.dashValue1 = toHalfFloat(dashValue1);
    s.dashValue2 = toHalfFloat(dashValue2);
    s.dashValue3 = toHalfFloat(dashValue3);

    s.dashFade = toHalfFloat(style.dashFade);
    s.dashAnimationSpeed = toHalfFloat(style.dashAnimationSpeed);

    s.offset = toHalfFloat(style.offset);

    s.dotted = toHalfFloat(style.dotted);

    s.dottedSkew = toHalfFloat(style.dottedSkew);

    auto buffer = SharedBytes((int64_t)&s, 1, sizeof(ShaderLineStyle));
    shader->setStyles(buffer);
}

void Line2dLayerObject::setScalingFactor(float factor) { shader->setDashingScaleFactor(factor); }

std::shared_ptr<GraphicsObjectInterface> Line2dLayerObject::getLineObject() { return line->asGraphicsObject(); }

std::shared_ptr<ShaderProgramInterface> Line2dLayerObject::getShaderProgram() { return shader->asShaderProgramInterface(); }
