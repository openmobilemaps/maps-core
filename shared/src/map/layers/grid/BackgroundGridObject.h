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

#include "BackgroundGridRange.h"
#include "Color.h"
#include "LineGroup2dLayerObject.h"
#include "MapInterface.h"

#include <optional>

/**
 * A tile-aligned grid covering the visible map, subdividing with the zoom. Meant to be drawn below
 * the map content, so something is visible where tiles have not loaded yet.
 *
 * Owned either by BackgroundGridLayer, when the grid is added as a layer of its own, or by the
 * vector layer's background sublayer, when a style asks for it.
 */
class BackgroundGridObject {
  public:
    BackgroundGridObject(const std::shared_ptr<MapInterface> &mapInterface, const Color &color);

    void setColor(const Color &color);

    void setAlpha(float alpha);

    /** Rebuilds the geometry when the visible cells changed. Call per frame, on the graphics thread. */
    void update();

    std::shared_ptr<GraphicsObjectInterface> getGraphicsObject();

    /** True once geometry has been uploaded, i.e. there is something to render. */
    bool hasGeometry() const { return range.has_value(); }

    /** Drops the geometry; the next update() rebuilds it. */
    void clear();

  private:
    void uploadStyles(double tierBlend);

    std::shared_ptr<MapInterface> mapInterface;
    std::shared_ptr<LineGroup2dLayerObject> grid;

    Color color;
    float alpha = 1.0f;

    // cell range currently uploaded to the gpu; unset forces a rebuild
    std::optional<BackgroundGridRange> range;
    // how far the newest tier has faded in, kept so setColor/setAlpha can re-upload mid-fade
    double blend = 1.0;
};
