/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "Vec2I.h"
#include "Vec2D.h"
#include "Vec3DHelper.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

// The style index is a uint16_t in both text backends. Its high bit switches
// point glyphs from screen billboards to the local tangent plane; the remaining
// bits continue to address the font style. Keep this in sync with the shaders.
namespace MapPitchedLabelProjection {
constexpr uint16_t styleIndexFlag = 0x8000;
constexpr double normalLift = 1.0 / 6378137.0; // one metre, in unit-sphere coordinates

struct Bounds {
    double minX;
    double minY;
    double maxX;
    double maxY;
};

struct ClipPoint {
    double x;
    double y;
    double w;
};

inline ClipPoint project(const std::vector<float> &vp, Vec3D point, double w) {
    return {vp[0] * point.x + vp[4] * point.y + vp[8] * point.z + vp[12] * w,
            vp[1] * point.x + vp[5] * point.y + vp[9] * point.z + vp[13] * w,
            vp[3] * point.x + vp[7] * point.y + vp[11] * point.z + vp[15] * w};
}

class Projection {
public:
    static std::optional<Projection> create(const Vec3D &anchor, const Vec3D &origin,
                                            const std::vector<float> &vp, const Vec2I &viewport,
                                            bool viewportRotationAligned, double textRotateDegrees) {
        if (vp.size() < 16 || viewport.x <= 0 || viewport.y <= 0) return std::nullopt;
        const double radius = Vec3DHelper::length(anchor);
        if (radius < 1e-9) return std::nullopt;
        const Vec3D normal = anchor * (1.0 / radius);
        Vec3D east = Vec3DHelper::crossProduct({0.0, 1.0, 0.0}, normal);
        if (Vec3DHelper::length(east) < 1e-9) east = Vec3DHelper::crossProduct({0.0, 0.0, 1.0}, normal);
        east = east * (1.0 / Vec3DHelper::length(east));
        const Vec3D south = Vec3DHelper::crossProduct(east, normal);
        const Vec3D lifted = anchor + normal * normalLift;
        const ClipPoint center = project(vp, lifted - origin, 1.0);
        if (center.w <= 1e-9 || !std::isfinite(center.w)) return std::nullopt;
        const ClipPoint eastDelta = project(vp, east, 0.0);
        const ClipPoint southDelta = project(vp, south, 0.0);
        const double inverseW2 = 1.0 / (center.w * center.w);
        const Vec2D je{0.5 * viewport.x * (eastDelta.x * center.w - center.x * eastDelta.w) * inverseW2,
                        -0.5 * viewport.y * (eastDelta.y * center.w - center.y * eastDelta.w) * inverseW2};
        const Vec2D js{0.5 * viewport.x * (southDelta.x * center.w - center.x * southDelta.w) * inverseW2,
                        -0.5 * viewport.y * (southDelta.y * center.w - center.y * southDelta.w) * inverseW2};

        // Solve only for the unrotated screen-horizontal tangent. Text rotation
        // happens afterwards in the plane; using the rotated direction for scale
        // would enlarge 45-degree labels dramatically on a steeply pitched map.
        const double determinant = je.x * js.y - js.x * je.y;
        if (std::abs(determinant) < 1e-12) return std::nullopt;
        Vec2D horizontal{js.y / determinant, -je.y / determinant};
        const double magnitude = std::hypot(horizontal.x, horizontal.y);
        if (magnitude < 1e-12) return std::nullopt;
        horizontal.x /= magnitude;
        horizontal.y /= magnitude;
        const double projectedBaseline = std::hypot(je.x * horizontal.x + js.x * horizontal.y,
                                                    je.y * horizontal.x + js.y * horizontal.y);
        if (projectedBaseline < 1e-9 || !std::isfinite(projectedBaseline)) return std::nullopt;
        const double textRotate = textRotateDegrees * (3.14159265358979323846 / 180.0);
        const double angle = (viewportRotationAligned ? std::atan2(horizontal.y, horizontal.x) : 0.0) + textRotate;
        return Projection(center, eastDelta, southDelta, viewport,
                          angle, 1.0 / projectedBaseline);
    }

    double angleRadians() const { return angle; }
    void rotateBy(double radians) { angle += radians; }
    double worldUnitsPerPixel() const { return unitsPerPixel; }

    // center and size are unrotated tangent-plane dimensions in unit-sphere units.
    // The shader applies the same +angle rotation after flipping quad Y downward.
    std::optional<Bounds> glyphBounds(Vec2D center, Vec2D size) const {
        Bounds bounds{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                      -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};
        for (double y : {-0.5, 0.5}) {
            for (double x : {-0.5, 0.5}) {
                const auto point = screenPoint({center.x + x * size.x, center.y + y * size.y});
                if (!point) return std::nullopt;
                bounds.minX = std::min(bounds.minX, point->x);
                bounds.minY = std::min(bounds.minY, point->y);
                bounds.maxX = std::max(bounds.maxX, point->x);
                bounds.maxY = std::max(bounds.maxY, point->y);
            }
        }
        return bounds;
    }

    std::optional<Vec2D> screenPoint(Vec2D unrotatedPlanePoint) const {
        const double c = std::cos(angle), s = std::sin(angle);
        const double e = c * unrotatedPlanePoint.x - s * unrotatedPlanePoint.y;
        const double v = s * unrotatedPlanePoint.x + c * unrotatedPlanePoint.y;
        // Projection is linear before dividing by W. Reuse the projected plane
        // basis for every corner instead of storing and applying the VP matrix.
        const ClipPoint clip{center.x + east.x * e + south.x * v,
                             center.y + east.y * e + south.y * v,
                             center.w + east.w * e + south.w * v};
        if (clip.w <= 1e-9 || !std::isfinite(clip.w)) return std::nullopt;
        return Vec2D{(clip.x / clip.w * 0.5 + 0.5) * viewport.x,
                      (0.5 - clip.y / clip.w * 0.5) * viewport.y};
    }

private:
    Projection(ClipPoint center, ClipPoint east, ClipPoint south, Vec2I viewport,
               double angle, double unitsPerPixel)
        : center(center), east(east), south(south), viewport(viewport),
          angle(angle), unitsPerPixel(unitsPerPixel) {}

    ClipPoint center;
    ClipPoint east;
    ClipPoint south;
    Vec2I viewport;
    double angle;
    double unitsPerPixel;
};
} // namespace MapPitchedLabelProjection
