/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorSourceSymbolCollisionManager.h"

#include <catch2/catch_test_macros.hpp>
#include <limits>

TEST_CASE("symbol placement notices terrain depth changes without a camera change") {
    auto description = std::shared_ptr<VectorMapDescription>(
        new VectorMapDescription("depth-snapshot-test", {}, {}, {}, {}, false, std::nullopt));
    const std::unordered_map<std::string, WeakActor<Tiled2dMapVectorSourceSymbolDataManager>> symbolManagers;
    Tiled2dMapVectorSourceSymbolCollisionManager manager(symbolManagers, description);

    const std::vector<double> vpMatrix(16, 0.0);
    const Vec2I viewport(100, 100);
    const Vec3D origin(0.0, 0.0, 0.0);
    const Vec3D cameraPosition(2.0, 0.0, 0.0);
    const auto place = [&](const float *depth, const Vec2I &size) {
        return manager.collisionDetection(vpMatrix, viewport, 0.0f, false, false, true,
                                          origin, cameraPosition, depth, size);
    };

    REQUIRE(place(nullptr, Vec2I(0, 0)));
    CHECK_FALSE(place(nullptr, Vec2I(0, 0)));

    const std::vector<float> farDepth(4, 1.0f);
    REQUIRE(place(farDepth.data(), Vec2I(2, 2))); // first completed snapshot
    CHECK_FALSE(place(farDepth.data(), Vec2I(2, 2)));

    const std::vector<float> nearDepth(4, 0.25f);
    REQUIRE(place(nearDepth.data(), Vec2I(2, 2))); // terrain appears behind a fixed camera
    CHECK_FALSE(place(nearDepth.data(), Vec2I(2, 2)));

    REQUIRE(place(nearDepth.data(), Vec2I(1, 4))); // same bytes, different dimensions
    CHECK_FALSE(place(nearDepth.data(), Vec2I(1, 4)));

    const std::vector<float> nanDepth(4, std::numeric_limits<float>::quiet_NaN());
    REQUIRE(place(nanDepth.data(), Vec2I(2, 2)));
    CHECK_FALSE(place(nanDepth.data(), Vec2I(2, 2))); // bitwise-stable NaNs do not relayout

    REQUIRE(place(nullptr, Vec2I(0, 0))); // snapshot removed
    CHECK_FALSE(place(nullptr, Vec2I(0, 0)));

}

TEST_CASE("symbol placement tracks depth transitions after camera movement") {
    auto description = std::shared_ptr<VectorMapDescription>(
        new VectorMapDescription("depth-transition-test", {}, {}, {}, {}, false, std::nullopt));
    const std::unordered_map<std::string, WeakActor<Tiled2dMapVectorSourceSymbolDataManager>> symbolManagers;
    Tiled2dMapVectorSourceSymbolCollisionManager manager(symbolManagers, description);

    std::vector<double> vpMatrix(16, 0.0);
    const Vec2I viewport(100, 100);
    const Vec3D origin(0.0, 0.0, 0.0);
    const Vec3D cameraPosition(2.0, 0.0, 0.0);
    const auto place = [&](const float *depth) {
        return manager.collisionDetection(vpMatrix, viewport, 0.0f, false, false, true,
                                          origin, cameraPosition, depth, Vec2I(2, 2));
    };

    const std::vector<float> farDepth(4, 1.0f);
    const std::vector<float> nearDepth(4, 0.25f);
    REQUIRE(place(farDepth.data()));
    place(farDepth.data()); // identical stationary depth may establish a baseline
    CHECK_FALSE(place(farDepth.data()));

    vpMatrix[0] = 1.0;
    REQUIRE(place(nearDepth.data())); // depth changes while the camera moves
    place(nearDepth.data()); // identical stationary depth may establish a baseline
    CHECK_FALSE(place(nearDepth.data()));

    const std::vector<float> changedDepth(4, 0.5f);
    REQUIRE(place(changedDepth.data())); // later depth-only changes still invalidate
    CHECK_FALSE(place(changedDepth.data()));

    vpMatrix[0] = 2.0;
    REQUIRE(place(farDepth.data()));
    REQUIRE(place(nullptr)); // first stationary frame removes depth after a moving depth frame
    CHECK_FALSE(place(nullptr));
    REQUIRE(place(nearDepth.data())); // depth can be restored at a fixed camera
    CHECK_FALSE(place(nearDepth.data()));
}
