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

#include "Vec2DHelper.h"

// Geometry is independent of paint heights. The shader collapses the roof bevel
// when rounded-roof is disabled or the extrusion is shorter than its edge radius.
struct PolygonExtrusionVertex {
    Vec2D position;
    Vec2D normal;
    Vec2D inset;
    double drop = 0;
    double level = 1;
    double normalUp = 1;
    Vec2D patternPosition{0, 0};
    double wall = 0;

    static PolygonExtrusionVertex mix(const PolygonExtrusionVertex &a, const PolygonExtrusionVertex &b, double t) {
        return {Vec2DHelper::interpolate(a.position, b.position, t), Vec2DHelper::interpolate(a.normal, b.normal, t),
                Vec2DHelper::interpolate(a.inset, b.inset, t),
                a.drop + (b.drop - a.drop) * t, a.level + (b.level - a.level) * t,
                a.normalUp + (b.normalUp - a.normalUp) * t,
                Vec2DHelper::interpolate(a.patternPosition, b.patternPosition, t),
                a.wall + (b.wall - a.wall) * t};
    }
};
