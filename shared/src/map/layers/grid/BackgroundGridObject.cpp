/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "BackgroundGridObject.h"
#include "CoordinateSystemFactory.h"
#include "CoordinateSystemIdentifiers.h"
#include "GraphicsObjectInterface.h"
#include "MapCameraInterface.h"
#include "MapConfig.h"
#include "RenderingContextInterface.h"
#include "ShaderFactoryInterface.h"

#include <algorithm>
#include <cmath>

namespace {
// a cell of roughly a tile's size on screen; the level is derived from this
constexpr double TARGET_CELL_PX = 256.0;
// Segments per cell edge on the globe, so the lines follow the curvature. How many are needed
// depends on the angular size of a cell, not on how many cells there are: the sagitta of a chord
// spanning a degrees is R*(1-cos(a/2)), well under a pixel at 3 degrees for any on-screen globe.
// Zoomed in, cells are far smaller than that and a single straight segment is already exact.
constexpr double MAX_SEGMENT_DEGREES = 3.0;
constexpr int64_t MAX_SUBDIVISIONS_3D = 4;

// Weight per tier, from the lines this level just added to the ones that have been there longest.
// A line moves one tier down per level zoomed in, and the ramp is sampled between its own tier and
// the next one by the level's blend, so a line grows into its new weight instead of stepping into it.
constexpr float TIER_OPACITY[BACKGROUND_GRID_TIERS] = {0.0f, 0.55f, 0.8f, 1.0f};
constexpr float TIER_WIDTH_PX[BACKGROUND_GRID_TIERS] = {1.0f, 1.0f, 1.15f, 1.35f};
// viewport samples per axis used to find the visible region on the globe
constexpr int32_t SCREEN_SAMPLES = 8;

/** The visible part of the globe, and the scale at which it is on screen. */
struct GlobeView {
    double minLon, maxLon, minLat, maxLat;
    // spanDegrees of longitude are drawn across spanPixels of screen
    double spanDegrees, spanPixels;
};

/**
 * MapCamera3d::getVisibleRect() is a stub in orbit mode, so the visible lat/lon region is sampled
 * from the viewport instead. Returns nullopt if the globe is not on screen at all.
 */
std::optional<GlobeView> visibleGlobeBounds(const std::shared_ptr<MapCameraInterface> &camera, const Vec2I &viewport) {
    GlobeView view{};
    bool anyHit = false;
    bool anyMiss = false;
    double refLon = 0.0;
    int32_t minHitX = SCREEN_SAMPLES, maxHitX = 0;

    // probe the viewport centre first, so the reference point for unwrapping is the point the
    // camera looks at rather than whichever sample happens to hit first
    const Coord centreHit = camera->coordFromScreenPosition(Vec2F(viewport.x * 0.5f, viewport.y * 0.5f));
    if (centreHit.systemIdentifier == CoordinateSystemIdentifiers::EPSG4326()) {
        refLon = view.minLon = view.maxLon = centreHit.x;
        view.minLat = view.maxLat = centreHit.y;
        anyHit = true;
    }

    for (int32_t iy = 0; iy <= SCREEN_SAMPLES; iy++) {
        for (int32_t ix = 0; ix <= SCREEN_SAMPLES; ix++) {
            const Coord hit = camera->coordFromScreenPosition(Vec2F((float)(viewport.x * ix / (double)SCREEN_SAMPLES),
                                                                    (float)(viewport.y * iy / (double)SCREEN_SAMPLES)));
            if (hit.systemIdentifier != CoordinateSystemIdentifiers::EPSG4326()) {
                anyMiss = true; // the ray passed the globe
                continue;
            }
            minHitX = std::min(minHitX, ix);
            maxHitX = std::max(maxHitX, ix);
            double lon = hit.x;
            if (!anyHit) {
                refLon = lon;
                view.minLon = view.maxLon = lon;
                view.minLat = view.maxLat = hit.y;
                anyHit = true;
                continue;
            }
            // unwrap around the reference hit, so a view across the antimeridian stays contiguous
            while (lon - refLon > 180.0) {
                lon -= 360.0;
            }
            while (lon - refLon < -180.0) {
                lon += 360.0;
            }
            view.minLon = std::min(view.minLon, lon);
            view.maxLon = std::max(view.maxLon, lon);
            view.minLat = std::min(view.minLat, hit.y);
            view.maxLat = std::max(view.maxLat, hit.y);
        }
    }

    if (!anyHit) {
        return std::nullopt;
    }

    view.spanDegrees = view.maxLon - view.minLon;
    view.spanPixels = viewport.x;

    if (anyMiss) {
        // The silhouette is on screen and samples cannot bracket it, because degrees per pixel
        // diverge there. Cover the whole world: the visible region is a spherical cap, and a
        // lat/lon box cannot describe one that reaches over a pole - clipping to the facing
        // hemisphere would drop half the meridians in a polar view. The cell cap keeps the
        // geometry small, and the back of the globe is hidden by whatever is drawn above.
        view.minLon = -180.0;
        view.maxLon = 180.0;
        view.minLat = -90.0;
        view.maxLat = 90.0;
        // the box is the whole world, but only a hemisphere is drawn, across the globe's disc
        view.spanDegrees = 180.0;
        view.spanPixels = std::max(1.0, (maxHitX - minHitX) / (double)SCREEN_SAMPLES * viewport.x);
    }
    return view;
}

} // namespace

BackgroundGridObject::BackgroundGridObject(const std::shared_ptr<MapInterface> &mapInterface, const Color &color)
    : mapInterface(mapInterface)
    , color(color) {
    auto shaderFactory = mapInterface->getShaderFactory();
    // the simple shader: the grid uses no dashes, dots, gaps or offsets, and this one carries 8
    // half floats per style instead of 23 and skips all of that in the fragment stage. It still
    // antialiases, so nothing is lost.
    auto shader = mapInterface->is3d() ? shaderFactory->createUnitSphereSimpleLineGroupShader()
                                       : shaderFactory->createSimpleLineGroupShader();
    auto lineObject = mapInterface->getGraphicsObjectFactory()->createLineGroup(shader->asShaderProgramInterface());
    lineObject->asGraphicsObject()->setDebugLabel("BackgroundGrid");
    grid = std::make_shared<LineGroup2dLayerObject>(mapInterface->getCoordinateConverterHelper(), lineObject, shader,
                                                    mapInterface->is3d(), true);
    uploadStyles(blend);
}

std::shared_ptr<GraphicsObjectInterface> BackgroundGridObject::getGraphicsObject() { return grid->getLineObject(); }

void BackgroundGridObject::clear() {
    grid->getLineObject()->clear();
    range.reset();
}

void BackgroundGridObject::setColor(const Color &color) {
    this->color = color;
    uploadStyles(blend);
}

void BackgroundGridObject::setAlpha(float alpha) {
    this->alpha = alpha;
    uploadStyles(blend);
}

void BackgroundGridObject::update() {
    auto mapInterface = this->mapInterface;
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    auto grid = this->grid;
    if (!camera || !renderingContext || !grid) {
        return;
    }

    const bool is3d = mapInterface->is3d();
    // the unit sphere is not a projection with a tile grid of its own; draw the lat/lon graticule there
    const auto gridSystem = is3d ? CoordinateSystemFactory::getEpsg4326System() : mapInterface->getMapConfig().mapCoordinateSystem;
    const double boundsMinX = std::min(gridSystem.bounds.topLeft.x, gridSystem.bounds.bottomRight.x);
    const double boundsMaxX = std::max(gridSystem.bounds.topLeft.x, gridSystem.bounds.bottomRight.x);
    const double boundsMinY = std::min(gridSystem.bounds.topLeft.y, gridSystem.bounds.bottomRight.y);
    const double boundsMaxY = std::max(gridSystem.bounds.topLeft.y, gridSystem.bounds.bottomRight.y);
    const double worldSize = boundsMaxX - boundsMinX;

    const auto viewport = renderingContext->getViewportSize();
    double visMinX, visMaxX, visMinY, visMaxY;
    double globeSpanDegrees = 0.0, globeSpanPixels = 1.0;
    if (is3d) {
        const auto view = visibleGlobeBounds(camera, viewport);
        if (!view) {
            return;
        }
        visMinX = view->minLon;
        visMaxX = view->maxLon;
        visMinY = view->minLat;
        visMaxY = view->maxLat;
        globeSpanDegrees = view->spanDegrees;
        globeSpanPixels = view->spanPixels;
    } else {
        const auto visibleRect = camera->getVisibleRect();
        visMinX = std::max(boundsMinX, std::min(visibleRect.topLeft.x, visibleRect.bottomRight.x));
        visMaxX = std::min(boundsMaxX, std::max(visibleRect.topLeft.x, visibleRect.bottomRight.x));
        visMinY = std::min(visibleRect.topLeft.y, visibleRect.bottomRight.y);
        visMaxY = std::max(visibleRect.topLeft.y, visibleRect.bottomRight.y);
    }
    visMinY = std::max(boundsMinY, visMinY);
    visMaxY = std::min(boundsMaxY, visMaxY);

    if (worldSize <= 0.0 || viewport.x <= 0 || visMaxX <= visMinX || visMaxY <= visMinY) {
        return;
    }

    // aim for cells of roughly a tile's size on screen; halving the cell per level makes the grid
    // subdivide along the tile grid as one zooms in. On the globe the camera reports map units in
    // the unit sphere system, not in the grid system, so the scale is taken from the visible extent.
    const double targetCell =
            is3d ? globeSpanDegrees * TARGET_CELL_PX / globeSpanPixels : camera->mapUnitsFromPixels(TARGET_CELL_PX);
    if (targetCell <= 0.0) {
        return;
    }

    // longitude wraps on the globe, projected coordinates do not
    const auto next = computeBackgroundGridRange(BackgroundGridWorld{boundsMinX, boundsMinY, boundsMaxY, worldSize},
                                                 BackgroundGridBox{visMinX, visMaxX, visMinY, visMaxY}, targetCell, is3d);
    // the fade runs continuously, the geometry only changes when the covered cells do
    if (next.blend != blend) {
        uploadStyles(next.blend);
    }
    if (range && *range == next) {
        return;
    }

    const double cell = next.cell;
    const int64_t x0 = next.x0, x1 = next.x1, y0 = next.y0, y1 = next.y1;

    const int32_t systemIdentifier = gridSystem.identifier;
    const double lineMinX = boundsMinX + x0 * cell;
    const double lineMaxX = boundsMinX + x1 * cell;
    const double lineMinY = boundsMinY + y0 * cell;
    const double lineMaxY = boundsMinY + y1 * cell;

    std::vector<std::tuple<std::vector<Coord>, int>> lines;
    lines.reserve((size_t)((x1 - x0 + 1) + (y1 - y0 + 1)));

    // straight in 2d; on the globe subdivided only as far as the curvature over a cell needs
    const int64_t segmentsPerCell =
            is3d ? std::clamp((int64_t)std::ceil(cell / MAX_SEGMENT_DEGREES), (int64_t)1, MAX_SUBDIVISIONS_3D) : 1;
    const int64_t verticalSteps = is3d ? std::max((int64_t)1, (y1 - y0) * segmentsPerCell) : 1;
    for (int64_t i = x0; i <= x1; i++) {
        const double x = boundsMinX + i * cell;
        std::vector<Coord> points;
        points.reserve((size_t)verticalSteps + 1);
        for (int64_t s = 0; s <= verticalSteps; s++) {
            points.emplace_back(systemIdentifier, x, lineMinY + (lineMaxY - lineMinY) * s / (double)verticalSteps, 0.0);
        }
        lines.emplace_back(std::move(points), backgroundGridTier(i));
    }

    const int64_t horizontalSteps = is3d ? std::max((int64_t)1, (x1 - x0) * segmentsPerCell) : 1;
    for (int64_t j = y0; j <= y1; j++) {
        const double y = boundsMinY + j * cell;
        std::vector<Coord> points;
        points.reserve((size_t)horizontalSteps + 1);
        for (int64_t s = 0; s <= horizontalSteps; s++) {
            points.emplace_back(systemIdentifier, lineMinX + (lineMaxX - lineMinX) * s / (double)horizontalSteps, y, 0.0);
        }
        lines.emplace_back(std::move(points), backgroundGridTier(j));
    }

    const Coord center(systemIdentifier, (lineMinX + lineMaxX) * 0.5, (lineMinY + lineMaxY) * 0.5, 0.0);
    const auto renderCenter = mapInterface->getCoordinateConverterHelper()->convertToRenderSystem(center);
    const Vec3D origin = is3d ? Vec3D(std::sin(renderCenter.y) * std::cos(renderCenter.x), std::cos(renderCenter.y),
                                      -std::sin(renderCenter.y) * std::sin(renderCenter.x))
                              : Vec3D(renderCenter.x, renderCenter.y, 0.0);

    grid->setLines(lines, origin, LineCapType::BUTT, LineJoinType::MITER, false);
    grid->getLineObject()->setup(renderingContext);

    range = next;
}

void BackgroundGridObject::uploadStyles(double tierBlend) {
    auto grid = this->grid;
    if (!grid) {
        return;
    }
    blend = tierBlend;

    // ease the fade, so lines do not creep in linearly with the zoom
    const float t = (float)(tierBlend * tierBlend * (3.0 - 2.0 * tierBlend));

    std::vector<LineStyle> styles;
    styles.reserve(BACKGROUND_GRID_TIERS);
    for (int32_t tier = 0; tier < BACKGROUND_GRID_TIERS; tier++) {
        const int32_t next = std::min(tier + 1, BACKGROUND_GRID_TIERS - 1);
        const float opacity = alpha * (TIER_OPACITY[tier] + (TIER_OPACITY[next] - TIER_OPACITY[tier]) * t);
        const float width = TIER_WIDTH_PX[tier] + (TIER_WIDTH_PX[next] - TIER_WIDTH_PX[tier]) * t;
        styles.emplace_back(ColorStateList(color, color), ColorStateList(color, color), opacity, 0.0f, SizeType::SCREEN_PIXEL,
                            width, 0.0f, std::vector<float>{}, 0.0f, 0.0f, LineCapType::BUTT, LineJoinType::MITER, 0.0f, false,
                            0.0f);
    }
    grid->setSimpleStyles(styles);
}
