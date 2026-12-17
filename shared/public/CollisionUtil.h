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

#include "CircleD.h"
#include "CollisionPrimitives.h"
#include "LogarithmicDepth.h"
#include "MatrixD.h"
#include "RectD.h"
#include "RectD.h"
#include "TrigonometryLUT.h"
#include "Vec2D.h"
#include "Vec3D.h"
#include "Vec4D.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

class CollisionUtil {

public:
    static bool checkRectCollision(const RectD &rect1, const RectD &rect2, int32_t addSpacing = 0) {
        return (rect1.x < (rect2.x + rect2.width + addSpacing)) &&
               ((rect1.x + rect1.width) > (rect2.x - addSpacing)) &&
               (rect1.y < (rect2.y + rect2.height + addSpacing)) &&
               ((rect1.y + rect1.height) > (rect2.y - addSpacing));
    }

    static bool checkCircleCollision(const CircleD &circle1, const CircleD &circle2, int32_t addSpacing = 0) {
        double dX = circle1.x - circle2.x;
        double dY = circle1.y - circle2.y;
        double distanceSq = dX * dX + dY * dY;
        double r = circle1.radius + circle2.radius + addSpacing;
        return distanceSq < (r * r);
    }

    static bool checkRectCircleCollision(const CollisionRectD &rect, const CircleD &circle, int32_t addSpacing = 0) {
        double minX = std::min(rect.x + rect.width, rect.x);
        double minY = std::min(rect.y + rect.height, rect.y);
        double closestX = std::max(minX, std::min(minX + rect.width, circle.x));
        double closestY = std::max(minY, std::min(minY + rect.height, circle.y));
        double dX = closestX - circle.x;
        double dY = closestY - circle.y;
        double r = circle.radius + addSpacing;
        return (dX * dX + dY * dY) < (r * r);
    }

    static bool checkRectCircleCollision(const RectD &rect, const CircleD &circle, int32_t addSpacing = 0) {
        double minX = std::min(rect.x + rect.width, rect.x);
        double minY = std::min(rect.y + rect.height, rect.y);
        double closestX = std::max(minX, std::min(minX + rect.width, circle.x));
        double closestY = std::max(minY, std::min(minY + rect.height, circle.y));
        double dX = closestX - circle.x;
        double dY = closestY - circle.y;
        double r = circle.radius + addSpacing;
        return (dX * dX + dY * dY) < (r * r);
    }

    static bool checkCirclesCollision(const std::vector<CircleD> &circles, const CircleD &circle2, int32_t addSpacing = 0) {
        for (const auto &circle1 : circles) {
            double dX = circle1.x - circle2.x;
            double dY = circle1.y - circle2.y;
            double distanceSq = dX * dX + dY * dY;
            double r = circle1.radius + circle2.radius + addSpacing;
            if (distanceSq < (r * r)) {
                return true;
            }
        }
        return false;
    }

    // Minimum NDC-z tolerance when comparing a symbol anchor against the depth snapshot; floor
    // for the world-space clearance below, absorbing depth-buffer quantization
    static constexpr double DEPTH_OCCLUSION_BIAS = 1e-5;
    // World-space clearance for the terrain occlusion test: terrain only occludes an anchor if
    // it would still be in front of the anchor raised by this amount. Meters converted to
    // unit-sphere radii, matching the elevation encoding (see Tiled2dMapElevationProvider).
    static constexpr double DEPTH_OCCLUSION_CLEARANCE_M = 200.0;
    static constexpr double DEPTH_OCCLUSION_CLEARANCE = DEPTH_OCCLUSION_CLEARANCE_M / 6378137.0;

    struct CollisionEnvironment {
        const std::vector<double> &vpMatrix;
        const bool is3d;
        Vec4D &temp1;
        Vec4D &temp2;
        const double halfWidth;
        const double halfHeight;
        const double sinNegGridAngle;
        const double cosNegGridAngle;
        const Vec3D &origin;
        // absolute (non-origin-relative) camera position on/above the unit sphere; used
        // for the globe horizon visibility test in 3d
        const Vec3D cameraPosition;
        // optional CPU depth snapshot of the scene rendered below the symbols (float32 NDC z,
        // row 0 at NDC y = +1); when set, anchors behind the terrain are reported as occluded
        const float *depthBuffer;
        const int32_t depthWidth;
        const int32_t depthHeight;
        const LogarithmicDepthSettings logarithmicDepthSettings;
        // set by getProjectedRectangle when the anchor failed the depth test
        bool anchorOccluded = false;

        CollisionEnvironment(
                             const std::vector<double>& vpMatrix,
                             const bool is3d,
                             Vec4D& temp1,
                             Vec4D& temp2,
                             const double halfWidth,
                             const double halfHeight,
                             const double sinNegGridAngle,
                             const double cosNegGridAngle,
                             const Vec3D &origin,
                             const Vec3D &cameraPosition = Vec3D(0.0, 0.0, 0.0),
                             const float *depthBuffer = nullptr,
                             const int32_t depthWidth = 0,
                             const int32_t depthHeight = 0,
                             const LogarithmicDepthSettings &logarithmicDepthSettings = LogarithmicDepthSettings(false, 1.0, 2.0))
        : vpMatrix(vpMatrix),
        is3d(is3d),
        temp1(temp1),
        temp2(temp2),
        halfWidth(halfWidth),
        halfHeight(halfHeight),
        sinNegGridAngle(sinNegGridAngle),
        cosNegGridAngle(cosNegGridAngle),
        origin(origin),
        cameraPosition(cameraPosition),
        depthBuffer(depthBuffer),
        depthWidth(depthWidth),
        depthHeight(depthHeight),
        logarithmicDepthSettings(logarithmicDepthSettings)
        {}
    };

    static std::optional<CircleD> getProjectedCircle(double x, double y, double radius, CollisionEnvironment &env) {
        if (env.is3d) {
            // in 3d, map-aligned collision circles come from the line label layout, which happens
            // in screen space (pixels, y down from the top, terrain height already included; see
            // SymbolLineGeometryCache::ensureScreenProjection3D) — they are already projected and
            // only need the flip into the collision grid's y-up orientation
            return CircleD{x, 2.0 * env.halfHeight - y, radius};
        } else {
            // Circles lie in z=0; only x, y and w contribute to their projection.
            const auto &m = env.vpMatrix;
            const double dx = x - env.origin.x;
            const double dy = y - env.origin.y;
            const double w = m[3] * dx + m[7] * dy + m[15];
            const double originX = ((m[0] * dx + m[4] * dy + m[12]) / w) * env.halfWidth + env.halfWidth;
            const double originY = ((m[1] * dx + m[5] * dy + m[13]) / w) * env.halfHeight + env.halfHeight;
            const double radiusX = (m[0] * radius + m[4] * radius) * env.halfWidth;
            const double radiusY = (m[1] * radius + m[5] * radius) * env.halfHeight;
            double iRadius = std::sqrt(radiusX * radiusX + radiusY * radiusY);
            return CircleD {originX, originY, iRadius};
        }
    }

    static std::optional<CircleD> getProjectedCircle(const CollisionCircleD &circle, CollisionEnvironment &env) {
        return getProjectedCircle(circle.x, circle.y, circle.radius, env);
    }

    static std::optional<RectD> getProjectedRectangle(const CollisionRectD &rectangle, CollisionEnvironment &env,
                                                     Vec2D *projectedAnchor = nullptr) {
        if (env.is3d) {
            double sinX, cosX, sinY, cosY;
            lut::sincos(rectangle.anchorY, sinY, cosY);
            lut::sincos(rectangle.anchorX, sinX, cosX);

            const double pX = sinY * cosX;
            const double pY = cosY;
            const double pZ = -sinY * sinX;

            const double r = 1.0 + rectangle.elevation;
            const double horizonRadius = std::max(1.0, r);
            const double cameraRadiusSquared = env.cameraPosition.x * env.cameraPosition.x +
                                               env.cameraPosition.y * env.cameraPosition.y +
                                               env.cameraPosition.z * env.cameraPosition.z;
            // The camera and elevated anchor can each see beyond the sea-level tangent.
            // Their angular horizon limits add: cos(alpha + beta) * |C| * r
            // = 1 - sqrt((|C|^2 - 1) * (r^2 - 1)). At r=1 this is the old dot(C,P)>1 test.
            const double horizonExtension = std::sqrt(std::max(0.0, cameraRadiusSquared - 1.0) *
                                                      (horizonRadius * horizonRadius - 1.0));
            const double anchorDotCamera = horizonRadius *
                (pX * env.cameraPosition.x + pY * env.cameraPosition.y + pZ * env.cameraPosition.z);
            if (anchorDotCamera <= 1.0 - horizonExtension) {
                return std::nullopt;
            }

            // project the anchor at terrain height, matching the shader-raised label anchor
            env.temp2.x = r * pX - env.origin.x;
            env.temp2.y = r * pY - env.origin.y;
            env.temp2.z = r * pZ - env.origin.z;
            env.temp2.w = 1.0;

            MatrixD::multiply(env.vpMatrix, env.temp2, env.temp1);

            if (env.temp1.w <= 0.0) {
                // behind the camera
                return std::nullopt;
            }

            env.temp1.x /= env.temp1.w;
            env.temp1.y /= env.temp1.w;

            // Offscreen anchors have no corresponding depth sample. Leave their
            // projected bounds to CollisionGrid so persistent placement is retained.
            if (env.depthBuffer && env.depthWidth > 0 && env.depthHeight > 0 &&
                env.temp1.x >= -1.0 && env.temp1.x <= 1.0 &&
                env.temp1.y >= -1.0 && env.temp1.y <= 1.0) {
                const double anchorDepth = LogarithmicDepth::ndc(
                    env.logarithmicDepthSettings, env.temp1.w, env.temp1.z / env.temp1.w);
                const double screenX = (env.temp1.x * 0.5 + 0.5) * env.depthWidth;
                const double screenY = (0.5 - env.temp1.y * 0.5) * env.depthHeight;
                // An anchor can straddle a steep terrain silhouette even when its single
                // containing pixel is clear. Test the four nearest pixel centers so a
                // foreground edge within one pixel of the anchor hides the whole label.
                const int32_t x0 = std::clamp((int32_t)std::floor(screenX - 0.5), 0, env.depthWidth - 1);
                const int32_t y0 = std::clamp((int32_t)std::floor(screenY - 0.5), 0, env.depthHeight - 1);
                const int32_t x1 = std::min(x0 + 1, env.depthWidth - 1);
                const int32_t y1 = std::min(y0 + 1, env.depthHeight - 1);
                const float terrainDepth = std::min({env.depthBuffer[y0 * env.depthWidth + x0],
                                                     env.depthBuffer[y0 * env.depthWidth + x1],
                                                     env.depthBuffer[y1 * env.depthWidth + x0],
                                                     env.depthBuffer[y1 * env.depthWidth + x1]});

                // translate the world-space clearance into an NDC-z tolerance at this distance by
                // projecting the anchor again, raised by the clearance; NDC depth is non-linear, so
                // a fixed bias would be overly strict close-up (peaks) and too lax far away
                env.temp2.x = (r + DEPTH_OCCLUSION_CLEARANCE) * pX - env.origin.x;
                env.temp2.y = (r + DEPTH_OCCLUSION_CLEARANCE) * pY - env.origin.y;
                env.temp2.z = (r + DEPTH_OCCLUSION_CLEARANCE) * pZ - env.origin.z;
                env.temp2.w = 1.0;
                Vec4D raisedProjected(0.0, 0.0, 0.0, 0.0);
                MatrixD::multiply(env.vpMatrix, env.temp2, raisedProjected);
                double bias = DEPTH_OCCLUSION_BIAS;
                if (raisedProjected.w > 0.0) {
                    const double raisedDepth = LogarithmicDepth::ndc(
                        env.logarithmicDepthSettings, raisedProjected.w, raisedProjected.z / raisedProjected.w);
                    bias = std::max(bias, std::abs(anchorDepth - raisedDepth));
                }

                if (anchorDepth > terrainDepth + bias) {
                    // anchor is behind the already-rendered scene (terrain); hide the symbol
                    env.anchorOccluded = true;
                    return std::nullopt;
                }
            }

            double originX = (env.temp1.x * env.halfWidth + env.halfWidth);
            double originY = (env.temp1.y * env.halfHeight + env.halfHeight);
            if (projectedAnchor) {
                *projectedAnchor = Vec2D(originX, originY);
            }

            originX += rectangle.x;
            originY -= rectangle.y;

            double w = rectangle.width;
            double h = rectangle.height;

            return RectD {originX , originY - h, std::abs(w), std::abs(h)};
        } else {
            env.temp2.x = rectangle.x - rectangle.anchorX;
            env.temp2.y = rectangle.y - rectangle.anchorY;
            env.temp2.z = 0.0;
            env.temp2.w = 1.0;

            // Rotate and move to the correct position
            double rotatedX = env.temp2.x * env.cosNegGridAngle - env.temp2.y * env.sinNegGridAngle;
            double rotatedY = env.temp2.x * env.sinNegGridAngle + env.temp2.y * env.cosNegGridAngle;

            env.temp2.x = rotatedX + rectangle.anchorX - env.origin.x;
            env.temp2.y = rotatedY + rectangle.anchorY - env.origin.y;

            const auto &m = env.vpMatrix;
            if (projectedAnchor) {
                const double x = rectangle.anchorX - env.origin.x;
                const double y = rectangle.anchorY - env.origin.y;
                const double w = m[3] * x + m[7] * y + m[15];
                *projectedAnchor = Vec2D((m[0] * x + m[4] * y + m[12]) / w * env.halfWidth + env.halfWidth,
                                        (m[1] * x + m[5] * y + m[13]) / w * env.halfHeight + env.halfHeight);
            }
            env.temp1.x = m[0] * env.temp2.x + m[4] * env.temp2.y + m[12];
            env.temp1.y = m[1] * env.temp2.x + m[5] * env.temp2.y + m[13];
            env.temp1.w = m[3] * env.temp2.x + m[7] * env.temp2.y + m[15];

            double originX = (env.temp1.x / env.temp1.w) * env.halfWidth + env.halfWidth;
            double originY = (env.temp1.y / env.temp1.w) * env.halfHeight + env.halfHeight;

            // Calculate rotated width
            env.temp2.x = rectangle.width * env.cosNegGridAngle;
            env.temp2.y = rectangle.width * env.sinNegGridAngle;
            env.temp2.z = 0.0;
            env.temp2.w = 0.0;

            double w = m[0] * env.temp2.x + m[4] * env.temp2.y;
            double h = m[1] * env.temp2.x + m[5] * env.temp2.y;

            // Calculate rotated height
            env.temp2.x = -rectangle.height * env.sinNegGridAngle;
            env.temp2.y = rectangle.height * env.cosNegGridAngle;
            env.temp2.z = 0.0;
            env.temp2.w = 0.0;

            w += m[0] * env.temp2.x + m[4] * env.temp2.y;
            h += m[1] * env.temp2.x + m[5] * env.temp2.y;

            double width = w * env.halfWidth;
            double height = h * env.halfHeight;

            originX = std::min(originX, originX + width);
            originY = std::min(originY, originY + height);

            return RectD {originX, originY, std::abs(width), std::abs(height)};
        }
    }

    static bool checkProjectedCirclesCollision(const std::vector<CircleD> &circles, const CircleD &circle2, CollisionEnvironment &env, int32_t addSpacing = 0) {
        for (const auto &circle : circles) {
            const auto &projectedCircle = getProjectedCircle(circle.x, circle.y, circle.radius, env);
            if (projectedCircle && checkCircleCollision(*projectedCircle, circle2, addSpacing)) {
                return true;
            }
        }
        return false;
    }
};
