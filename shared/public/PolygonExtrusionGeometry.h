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

#include "PolygonExtrusionVertex.h"
#include "RectD.h"
#include <cstdint>
#include <limits>
#include <vector>

struct PolygonExtrusionGeometry {
    std::vector<PolygonExtrusionVertex> vertices;
    std::vector<uint16_t> indices;
    Vec2D anchor{0, 0};

    // Input coordinates and radius use the same local metric. Tile cuts are
    // applied after rounding; they never acquire walls or rounded corners.
    // A nonzero lineWidth emits a centered wall strip with square roof edges.
    static PolygonExtrusionGeometry build(const std::vector<Vec2D> &coordinates,
                                          const std::vector<uint16_t> &triangles,
                                          const RectD &bounds, double radius,
                                          double maxSegmentLength = std::numeric_limits<double>::infinity(),
                                          double lineWidth = 0);
};
