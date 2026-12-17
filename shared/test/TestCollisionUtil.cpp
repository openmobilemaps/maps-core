/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "CollisionGrid.h"
#include "CollisionUtil.h"
#include "LogarithmicDepth.h"
#include "MatrixD.h"
#include "Vec2I.h"
#include "Vec2D.h"

#include <catch2/catch_test_macros.hpp>
#include <cmath>

namespace {

// spherical parametrization used by the collision code: P = (sinY*cosX, cosY, -sinY*sinX)
std::vector<double> makeVpMatrix(const Vec3D &eye, const Vec3D &center, const Vec3D &up, double fovy, double nearPlane,
                                 double farPlane) {
    std::vector<double> projection(16, 0.0);
    std::vector<double> view(16, 0.0);
    std::vector<double> vp(16, 0.0);
    MatrixD::perspectiveM(projection, 0, fovy, 1.0, nearPlane, farPlane);
    MatrixD::setLookAtM(view, 0, eye.x, eye.y, eye.z, center.x, center.y, center.z, up.x, up.y, up.z);
    MatrixD::multiplyMM(vp, 0, projection, 0, view, 0);
    return vp;
}

struct EnvHolder {
    std::vector<double> vpMatrix;
    Vec4D temp1 = Vec4D(0, 0, 0, 0);
    Vec4D temp2 = Vec4D(0, 0, 0, 0);
    Vec3D origin = Vec3D(0, 0, 0);
    Vec3D cameraPosition;
    CollisionUtil::CollisionEnvironment env;

    EnvHolder(std::vector<double> vpMatrixIn, const Vec3D &cameraPositionIn,
              const float *depthBuffer = nullptr, int32_t depthWidth = 0, int32_t depthHeight = 0,
              const LogarithmicDepthSettings &logarithmicDepthSettings = LogarithmicDepthSettings(false, 1.0, 2.0))
        : vpMatrix(std::move(vpMatrixIn))
        , cameraPosition(cameraPositionIn)
        , env(vpMatrix, true, temp1, temp2, 50.0, 50.0, 0.0, 1.0, origin, cameraPosition,
              depthBuffer, depthWidth, depthHeight, logarithmicDepthSettings) {}
};

// (anchorX, anchorY) carry the spherical coordinates in the 3d rectangle path
CollisionRectD rectAt(double sphericalX, double sphericalY) {
    return CollisionRectD(sphericalX, sphericalY, 0.0, 0.0, 10.0, 10.0);
}

// NDC z of the point (r, 0, 0), i.e. the rectAt(0, pi/2) anchor raised to radius r
double depthAtRadius(const std::vector<double> &vpMatrix, double r) {
    Vec4D in(r, 0.0, 0.0, 1.0);
    Vec4D out(0.0, 0.0, 0.0, 0.0);
    MatrixD::multiply(vpMatrix, in, out);
    return out.z / out.w;
}

double logarithmicDepthAtRadius(const std::vector<double> &vpMatrix, double r,
                                const LogarithmicDepthSettings &settings) {
    Vec4D in(r, 0.0, 0.0, 1.0);
    Vec4D out(0.0, 0.0, 0.0, 0.0);
    MatrixD::multiply(vpMatrix, in, out);
    return LogarithmicDepth::ndc(settings, out.w, out.z / out.w);
}

} // namespace

TEST_CASE("CollisionGrid spaces matching upright line icons across features", "[symbol-line-placement]") {
    std::vector<double> matrix(16, 0.0);
    matrix[0] = matrix[5] = 2.0 / 1000;
    matrix[10] = matrix[15] = 1;
    matrix[12] = matrix[13] = -1;
    CollisionGrid grid(matrix, Vec2I(1000, 1000), 0, false, false, Vec3D(0, 0, 0));

    REQUIRE(grid.addAndCheckCollisionAlignedRect(CollisionRectD(100, 500, 90, 490, 20, 20, 42, 800)) == 0);
    CHECK(grid.addAndCheckCollisionAlignedRect(CollisionRectD(300, 500, 290, 490, 20, 20, 42, 800)) == 1);
    CHECK(grid.addAndCheckCollisionAlignedRect(CollisionRectD(950, 500, 940, 490, 20, 20, 42, 800)) == 0);
    CHECK(grid.addAndCheckCollisionAlignedRect(CollisionRectD(300, 500, 290, 490, 20, 20, 43, 800)) == 0);
}

TEST_CASE("CollisionGrid upright repeats measure projected anchor distance", "[symbol-line-placement]") {
    for (bool alwaysInsert : {false, true}) {
        for (double rotation : {0.0, 30.0, 90.0}) {
            const double sine = std::sin(rotation * M_PI / 180);
            const double cosine = std::cos(rotation * M_PI / 180);
            std::vector<double> matrix(16, 0.0);
            matrix[0] = matrix[5] = 2 * cosine / 1000;
            matrix[1] = 2 * sine / 1000;
            matrix[4] = -matrix[1];
            matrix[10] = matrix[15] = 1;
            matrix[12] = -cosine + sine;
            matrix[13] = -sine - cosine;

            const auto check = [&](double dx, double dy, uint8_t expected, double boxOffset = -10) {
                CollisionGrid grid(matrix, Vec2I(1000, 1000), rotation, alwaysInsert, false, Vec3D(0, 0, 0));
                REQUIRE(grid.addAndCheckCollisionAlignedRect(CollisionRectD(400, 400, 390, 390, 20, 20, 42, 200)) == 0);
                CHECK(grid.addAndCheckCollisionAlignedRect(
                          CollisionRectD(400 + dx, 400 + dy, 400 + dx + boxOffset, 390 + dy, 20, 20, 42, 200)) == expected);
            };
            check(200, 0, 0);
            check(199, 0, 1);
            check(120, 160, 0);
            check(150, 150, 0);
            check(140, 140, 1);
            check(200, 0, 0, -80);
            check(199, 0, 1, 80);
            check(19, 0, 1);
        }
    }
}

TEST_CASE("CollisionGrid repeat spacing preserves ordinary bounds collisions", "[symbol-line-placement]") {
    std::vector<double> matrix(16, 0.0);
    matrix[0] = matrix[5] = 2.0 / 1000;
    matrix[10] = matrix[15] = 1;
    matrix[12] = matrix[13] = -1;
    CollisionGrid grid(matrix, Vec2I(1000, 1000), 0, false, false, Vec3D(0, 0, 0));
    REQUIRE(grid.addAndCheckCollisionAlignedRect(CollisionRectD(100, 500, 90, 490, 20, 20, 42, 5)) == 0);
    CHECK(grid.addAndCheckCollisionAlignedRect(CollisionRectD(110, 500, 100, 490, 20, 20, 42, 5)) == 1);
    CHECK(grid.addAndCheckCollisionAlignedRect(CollisionRectD(110, 500, 100, 490, 20, 20, 43, 5)) == 1);
}

TEST_CASE("CollisionUtil returns the projected globe anchor without rectangle offsets", "[symbol-line-placement]") {
    const Vec3D eye(2.0, 0.0, 0.0);
    EnvHolder holder(makeVpMatrix(eye, Vec3D(0, 0, 0), Vec3D(0, 1, 0), 60.0, 0.1, 10.0), eye);
    Vec2D anchor(0, 0);
    const auto rectangle = CollisionUtil::getProjectedRectangle(
        CollisionRectD(0, M_PI_2, -10, -20, 20, 20), holder.env, &anchor);
    REQUIRE(rectangle.has_value());
    CHECK(std::abs(anchor.x - 50) < 1e-9);
    CHECK(std::abs(anchor.y - 50) < 1e-9);
    CHECK(std::abs(rectangle->x - 40) < 1e-9);
    CHECK(std::abs(rectangle->y - 50) < 1e-9);
}

TEST_CASE("CollisionGrid persistent placement ignores collisions within a label") {
    std::vector<double> matrix(16, 0.0);
    matrix[0] = matrix[5] = 2.0 / 1000;
    matrix[10] = matrix[15] = 1;
    matrix[12] = matrix[13] = -1;
    CollisionGrid grid(matrix, Vec2I(1000, 1000), 0, true, false, Vec3D(0, 0, 0));
    const std::vector<CollisionCircleD> label = {
        {400, 500, 12}, {415, 500, 12}, {430, 500, 12}, {445, 500, 12}
    };

    SECTION("overlapping glyphs are accepted and block subsequent labels") {
        REQUIRE(grid.addAndCheckCollisionCircles(label) == 0);
        CHECK(grid.addAndCheckCollisionCircles({CollisionCircleD(400, 500, 1)}) == 1);
        CHECK(grid.addAndCheckCollisionAlignedRect(CollisionRectD(0, 0, 444, 499, 2, 2)) == 1);
    }

    SECTION("a circle blocking the last glyph rejects the label but all glyphs are inserted") {
        REQUIRE(grid.addAndCheckCollisionCircles({CollisionCircleD(455, 500, 1)}) == 0);
        REQUIRE(grid.addAndCheckCollisionCircles(label) == 1);
        CHECK(grid.addAndCheckCollisionCircles({CollisionCircleD(400, 500, 1)}) == 1);
    }

    SECTION("a rectangle blocking the last glyph rejects the label but all glyphs are inserted") {
        REQUIRE(grid.addAndCheckCollisionAlignedRect(CollisionRectD(0, 0, 454, 499, 2, 2)) == 0);
        REQUIRE(grid.addAndCheckCollisionCircles(label) == 1);
        CHECK(grid.addAndCheckCollisionCircles({CollisionCircleD(400, 500, 1)}) == 1);
    }
}

TEST_CASE("CollisionUtil 3d globe horizon culling") {

    SECTION("orbit-style camera: near side projects, far side is culled") {
        // camera above P=(1,0,0) looking at the earth center
        const Vec3D eye(2.0, 0.0, 0.0);
        EnvHolder h(makeVpMatrix(eye, Vec3D(0, 0, 0), Vec3D(0, 1, 0), 60.0, 0.1, 10.0), eye);

        // point (1,0,0): x=0, y=pi/2 — visible, projects to the screen center
        const auto visible = CollisionUtil::getProjectedRectangle(rectAt(0.0, M_PI_2), h.env);
        REQUIRE(visible.has_value());
        REQUIRE(std::abs(visible->x - 50.0) < 1.0);

        // antipodal point (-1,0,0): x=pi — hidden behind the globe
        REQUIRE(!CollisionUtil::getProjectedRectangle(rectAt(M_PI, M_PI_2), h.env).has_value());
    }

    SECTION("pose-style camera near the surface looking at the horizon") {
        // regression: with the earth center at ~zero view depth, the previous projected-depth
        // heuristic culled every symbol; the horizon test must keep visible near-surface points
        const Vec3D eye(1.001, 0.0, 0.0);
        const Vec3D lookTarget(1.001, 0.0, 1.0); // tangential, along +z
        EnvHolder h(makeVpMatrix(eye, lookTarget, Vec3D(1, 0, 0), 60.0, 0.0001, 1.0), eye);

        // point slightly ahead of the camera on the surface: x=-0.01 -> ~(1, 0, 0.01)
        REQUIRE(CollisionUtil::getProjectedRectangle(rectAt(-0.01, M_PI_2), h.env).has_value());

        // same distance but behind the camera: passes the horizon test but must be rejected
        // as behind the camera (w <= 0)
        REQUIRE(!CollisionUtil::getProjectedRectangle(rectAt(0.01, M_PI_2), h.env).has_value());

        // beyond the horizon for this camera altitude (horizon at ~2.56 deg): culled
        REQUIRE(!CollisionUtil::getProjectedRectangle(rectAt(-0.1, M_PI_2), h.env).has_value());
    }

    SECTION("an elevated summit is visible beyond the surface horizon, but not through the globe") {
        const Vec3D eye(1.001, 0.0, 0.0);
        const auto vp = makeVpMatrix(eye, Vec3D(1.001, 0.0, 1.0), Vec3D(1, 0, 0),
                                     60.0, 0.0001, 1.0);
        EnvHolder h(vp, eye);
        const double elevation = 3000.0 / 6378137.0;
        const double surfaceHorizon = std::acos(1.0 / 1.001);
        const double summitHorizon = surfaceHorizon + std::acos(1.0 / (1.0 + elevation));
        REQUIRE(surfaceHorizon < 0.06);
        REQUIRE(0.06 < summitHorizon);
        REQUIRE(summitHorizon < 0.09);

        const CollisionRectD surface(-0.06, M_PI_2, 0.0, 0.0, 10.0, 10.0);
        const CollisionRectD visibleSummit(-0.06, M_PI_2, 0.0, 0.0, 10.0, 10.0, 0, 0, elevation);
        const CollisionRectD hiddenSummit(-0.09, M_PI_2, 0.0, 0.0, 10.0, 10.0, 0, 0, elevation);
        REQUIRE(!CollisionUtil::getProjectedRectangle(surface, h.env).has_value());
        REQUIRE(CollisionUtil::getProjectedRectangle(visibleSummit, h.env).has_value());
        REQUIRE(!CollisionUtil::getProjectedRectangle(hiddenSummit, h.env).has_value());
    }
}

TEST_CASE("CollisionUtil 3d rectangle anchors are projected at terrain height") {
    const Vec3D eye(2.0, 0.0, 0.0);
    EnvHolder h(makeVpMatrix(eye, Vec3D(0, 0, 0), Vec3D(0, 1, 0), 60.0, 0.1, 10.0), eye);

    // off-center anchor: raising it by terrain elevation must move the box on screen
    CollisionRectD seaLevel(-0.2, M_PI_2, 0.0, 0.0, 10.0, 10.0, 0, 0, 0.0);
    CollisionRectD elevated(-0.2, M_PI_2, 0.0, 0.0, 10.0, 10.0, 0, 0, 0.05);
    const auto seaLevelProjected = CollisionUtil::getProjectedRectangle(seaLevel, h.env);
    const auto elevatedProjected = CollisionUtil::getProjectedRectangle(elevated, h.env);
    REQUIRE(seaLevelProjected.has_value());
    REQUIRE(elevatedProjected.has_value());
    REQUIRE(std::abs(seaLevelProjected->x - elevatedProjected->x) > 0.5);
}

TEST_CASE("CollisionUtil 3d depth snapshot occlusion") {
    const Vec3D eye(2.0, 0.0, 0.0);
    const auto vpMatrix = makeVpMatrix(eye, Vec3D(0, 0, 0), Vec3D(0, 1, 0), 60.0, 0.1, 10.0);

    SECTION("far depth keeps the anchor, near depth occludes it and sets the flag") {
        const std::vector<float> farDepth(4 * 4, 1.0f);
        EnvHolder visible(vpMatrix, eye, farDepth.data(), 4, 4);
        REQUIRE(CollisionUtil::getProjectedRectangle(rectAt(0.0, M_PI_2), visible.env).has_value());
        REQUIRE(!visible.env.anchorOccluded);

        const std::vector<float> nearDepth(4 * 4, -1.0f);
        EnvHolder occluded(vpMatrix, eye, nearDepth.data(), 4, 4);
        REQUIRE(!CollisionUtil::getProjectedRectangle(rectAt(0.0, M_PI_2), occluded.env).has_value());
        REQUIRE(occluded.env.anchorOccluded);
    }

    SECTION("offscreen anchors do not sample unrelated depth at the viewport edge") {
        const std::vector<float> nearDepth(4 * 4, -1.0f);
        for (const auto shift : {Vec2D(-3.0, 0.0), Vec2D(3.0, 0.0),
                                 Vec2D(0.0, -3.0), Vec2D(0.0, 3.0)}) {
            auto shiftedVp = vpMatrix;
            // Shift clip x/y by w so the same visible hemisphere anchor moves offscreen.
            for (int column = 0; column < 4; ++column) {
                shiftedVp[column * 4] += shift.x * vpMatrix[column * 4 + 3];
                shiftedVp[column * 4 + 1] += shift.y * vpMatrix[column * 4 + 3];
            }
            EnvHolder outside(shiftedVp, eye, nearDepth.data(), 4, 4);
            REQUIRE(CollisionUtil::getProjectedRectangle(rectAt(0.0, M_PI_2), outside.env));
            CHECK_FALSE(outside.env.anchorOccluded);
            CollisionGrid grid(shiftedVp, Vec2I(100, 100), 0.0f, true, true,
                               Vec3D(0, 0, 0), eye, nearDepth.data(), Vec2I(4, 4));
            CHECK(grid.addAndCheckCollisionAlignedRect(rectAt(0.0, M_PI_2)) == 2);
        }
    }

    SECTION("a foreground silhouette in an adjacent pixel occludes the anchor") {
        std::vector<float> depth(4 * 4, 1.0f);
        depth[1 * 4 + 1] = -1.0f; // nearest 2x2 footprint, outside the old single-pixel sample
        EnvHolder occluded(vpMatrix, eye, depth.data(), 4, 4);
        REQUIRE(!CollisionUtil::getProjectedRectangle(rectAt(0.0, M_PI_2), occluded.env).has_value());
        REQUIRE(occluded.env.anchorOccluded);
    }

    SECTION("terrain beyond the anchor footprint does not occlude it") {
        std::vector<float> depth(4 * 4, 1.0f);
        depth[0] = -1.0f;
        EnvHolder visible(vpMatrix, eye, depth.data(), 4, 4);
        REQUIRE(CollisionUtil::getProjectedRectangle(rectAt(0.0, M_PI_2), visible.env).has_value());
        REQUIRE(!visible.env.anchorOccluded);
    }

    SECTION("world-space clearance: terrain must be clearly in front to occlude") {
        // terrain 100 m in front of the anchor (within the 200 m clearance): still visible
        const float slightlyInFront = (float)depthAtRadius(vpMatrix, 1.0 + 100.0 / 6378137.0);
        const std::vector<float> withinClearance(4 * 4, slightlyInFront);
        EnvHolder visible(vpMatrix, eye, withinClearance.data(), 4, 4);
        REQUIRE(CollisionUtil::getProjectedRectangle(rectAt(0.0, M_PI_2), visible.env).has_value());
        REQUIRE(!visible.env.anchorOccluded);

        // terrain 2000 m in front: occluded
        const float clearlyInFront = (float)depthAtRadius(vpMatrix, 1.0 + 2000.0 / 6378137.0);
        const std::vector<float> beyondClearance(4 * 4, clearlyInFront);
        EnvHolder occluded(vpMatrix, eye, beyondClearance.data(), 4, 4);
        REQUIRE(!CollisionUtil::getProjectedRectangle(rectAt(0.0, M_PI_2), occluded.env).has_value());
        REQUIRE(occluded.env.anchorOccluded);
    }

    SECTION("horizon-culled anchors do not count as depth-occluded") {
        const std::vector<float> nearDepth(4 * 4, -1.0f);
        EnvHolder h(vpMatrix, eye, nearDepth.data(), 4, 4);
        REQUIRE(!CollisionUtil::getProjectedRectangle(rectAt(M_PI, M_PI_2), h.env).has_value());
        REQUIRE(!h.env.anchorOccluded);
    }

    SECTION("logarithmic snapshots use logarithmic anchor and clearance depths") {
        const LogarithmicDepthSettings logarithmicSettings(true, 0.1, 10.0);
        const float clearlyInFront = static_cast<float>(
            logarithmicDepthAtRadius(vpMatrix, 1.0 + 2000.0 / 6378137.0, logarithmicSettings));
        const std::vector<float> depth(4 * 4, clearlyInFront);
        EnvHolder occluded(vpMatrix, eye, depth.data(), 4, 4, logarithmicSettings);
        REQUIRE(!CollisionUtil::getProjectedRectangle(rectAt(0.0, M_PI_2), occluded.env).has_value());
        REQUIRE(occluded.env.anchorOccluded);
    }

    SECTION("collision grid hides depth-occluded and horizon-culled anchors") {
        const std::vector<float> nearDepth(4 * 4, -1.0f);
        CollisionGrid grid(vpMatrix, Vec2I(100, 100), 0.0f, false, true, Vec3D(0, 0, 0), eye, nearDepth.data(), Vec2I(4, 4));
        REQUIRE(grid.addAndCheckCollisionAlignedRect(rectAt(0.0, M_PI_2)) == 1);
        REQUIRE(grid.addAndCheckCollisionAlignedRect(rectAt(M_PI, M_PI_2)) == 1);

        const std::vector<float> farDepth(4 * 4, 1.0f);
        CollisionGrid gridFar(vpMatrix, Vec2I(100, 100), 0.0f, false, true, Vec3D(0, 0, 0), eye, farDepth.data(), Vec2I(4, 4));
        REQUIRE(gridFar.addAndCheckCollisionAlignedRect(rectAt(0.0, M_PI_2)) == 0);
    }

    SECTION("map-aligned circle labels check terrain depth at their anchor") {
        const std::vector<float> nearDepth(4 * 4, -1.0f);
        CollisionGrid occluded(vpMatrix, Vec2I(100, 100), 0.0f, false, true,
                               Vec3D(0, 0, 0), eye, nearDepth.data(), Vec2I(4, 4));
        REQUIRE_FALSE(occluded.isAnchorVisible3d(0.0, M_PI_2, 0.0));

        const std::vector<float> farDepth(4 * 4, 1.0f);
        CollisionGrid visible(vpMatrix, Vec2I(100, 100), 0.0f, false, true,
                              Vec3D(0, 0, 0), eye, farDepth.data(), Vec2I(4, 4));
        REQUIRE(visible.isAnchorVisible3d(0.0, M_PI_2, 0.0));
    }

    SECTION("the same label becomes hidden beyond the globe and visible again") {
        const Vec3D farSideEye(-2.0, 0.0, 0.0);
        const auto farSideVp = makeVpMatrix(farSideEye, Vec3D(0, 0, 0), Vec3D(0, 1, 0), 60.0, 0.1, 10.0);
        CollisionGrid grid(vpMatrix, Vec2I(100, 100), 0.0f, false, true, Vec3D(0, 0, 0), eye);
        const auto label = rectAt(0.0, M_PI_2);
        REQUIRE(grid.addAndCheckCollisionAlignedRect(label) == 0);
        grid.reset(farSideVp, Vec2I(100, 100), 0.0f, false, true, Vec3D(0, 0, 0), farSideEye);
        REQUIRE(grid.addAndCheckCollisionAlignedRect(label) == 1);
        grid.reset(vpMatrix, Vec2I(100, 100), 0.0f, false, true, Vec3D(0, 0, 0), eye);
        REQUIRE(grid.addAndCheckCollisionAlignedRect(label) == 0);
    }

    SECTION("behind-camera anchors hide while top-edge rectangles still collide") {
        const Vec3D poseEye(1.001, 0.0, 0.0);
        const auto poseVp = makeVpMatrix(poseEye, Vec3D(1.001, 0.0, 1.0), Vec3D(1, 0, 0),
                                         60.0, 0.0001, 1.0);
        CollisionGrid poseGrid(poseVp, Vec2I(100, 100), 0.0f, false, true, Vec3D(0, 0, 0), poseEye);
        REQUIRE(poseGrid.addAndCheckCollisionAlignedRect(rectAt(0.01, M_PI_2)) == 1);

        CollisionGrid topGrid(vpMatrix, Vec2I(100, 100), 0.0f, false, true, Vec3D(0, 0, 0), eye);
        const CollisionRectD atTop(0.0, M_PI_2, 0.0, -50.0, 10.0, 20.0);
        REQUIRE(topGrid.addAndCheckCollisionAlignedRect(atTop) == 0);
        REQUIRE(topGrid.addAndCheckCollisionAlignedRect(atTop) == 1);
        const CollisionRectD fullyOffscreen(0.0, M_PI_2, 0.0, -1000.0, 10.0, 10.0);
        REQUIRE(topGrid.addAndCheckCollisionAlignedRect(fullyOffscreen) == 2);
    }
}

TEST_CASE("CollisionUtil 3d circles are screen-space passthrough") {
    // 3d map-aligned circles come from the line label layout in screen pixels (y down);
    // getProjectedCircle must only flip them into the grid's y-up orientation
    const Vec3D eye(2.0, 0.0, 0.0);
    EnvHolder h(makeVpMatrix(eye, Vec3D(0, 0, 0), Vec3D(0, 1, 0), 60.0, 0.1, 10.0), eye);

    const auto projected = CollisionUtil::getProjectedCircle(30.0, 10.0, 5.0, h.env);
    REQUIRE(projected.has_value());
    REQUIRE(projected->x == 30.0);
    REQUIRE(projected->y == 90.0); // viewport height (2 * halfHeight = 100) - y
    REQUIRE(projected->radius == 5.0);
}
