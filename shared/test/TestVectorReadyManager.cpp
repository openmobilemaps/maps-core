/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Actor.h"
#include "Coord.h"
#include "RectCoord.h"
#include "Tiled2dMapSource.h"
#include "Tiled2dMapVectorReadyManager.h"
#include "Tiled2dMapVersionedTileInfo.h"
#include "helper/TestScheduler.h"
#include <catch2/catch_test_macros.hpp>

namespace {
class RecordingSource : public Tiled2dMapSourceReadyInterface, public ActorObject {
  public:
    void setTileReady(const Tiled2dMapVersionedTileInfo &tile) override { readyTiles.push_back(tile); }
    std::vector<Tiled2dMapVersionedTileInfo> readyTiles;
};

Tiled2dMapVersionedTileInfo testTile(int x, size_t version = 1) {
    return Tiled2dMapVersionedTileInfo(
        Tiled2dMapTileInfo(RectCoord(Coord(3857, x, 1, 0), Coord(3857, x + 1, 0, 0)), x, 0, 0, 5, 5), version);
}
} // namespace

TEST_CASE("Vector ready manager combines the tile and symbol managers of one source") {
    auto scheduler = std::make_shared<TestScheduler>();
    Actor<RecordingSource> source(std::make_shared<Mailbox>(scheduler));
    Tiled2dMapVectorReadyManager manager(source.weakActor<Tiled2dMapSourceReadyInterface>());
    const size_t tileManager = manager.registerManager();
    const size_t symbolManager = manager.registerManager();
    const auto tile = testTile(0);
    auto readyCount = [&] {
        scheduler->drain();
        return source.unsafe()->readyTiles.size();
    };

    SECTION("symbol groups confirmed before the tile manager reports no content") {
        // the tile manager finds no layer to draw (e.g. all layers out of zoom range) after the
        // symbol manager already set up its groups; the tile used to stay pending forever
        manager.didProcessData(symbolManager, tile, 2);
        manager.setReady(symbolManager, tile, 2);
        REQUIRE(readyCount() == 0);
        manager.didProcessData(tileManager, tile, 0);
        REQUIRE(readyCount() == 1);
    }

    SECTION("tile content confirmed after the symbol manager reports no content") {
        manager.didProcessData(tileManager, tile, 1);
        manager.didProcessData(symbolManager, tile, 0);
        REQUIRE(readyCount() == 0);
        manager.setReady(tileManager, tile, 1);
        REQUIRE(readyCount() == 1);
    }

    SECTION("outstanding items of one manager keep the tile pending") {
        manager.didProcessData(tileManager, tile, 1);
        manager.didProcessData(symbolManager, tile, 3);
        manager.setReady(tileManager, tile, 1);
        REQUIRE(readyCount() == 0);
        manager.setReady(symbolManager, tile, 3);
        REQUIRE(readyCount() == 1);
    }

    SECTION("confirming more items than announced does not underflow") {
        manager.didProcessData(tileManager, tile, 1);
        manager.didProcessData(symbolManager, tile, 0);
        manager.setReady(tileManager, tile, 3);
        REQUIRE(readyCount() == 1);
    }

    SECTION("a removed tile is forgotten") {
        manager.didProcessData(tileManager, tile, 1);
        manager.remove({tile});
        manager.setReady(tileManager, tile, 1);
        manager.didProcessData(symbolManager, tile, 0);
        REQUIRE(readyCount() == 0);
    }

    SECTION("tiles are tracked independently") {
        const auto other = testTile(1);
        manager.didProcessData(tileManager, tile, 1);
        manager.didProcessData(symbolManager, tile, 0);
        manager.didProcessData(tileManager, other, 0);
        manager.didProcessData(symbolManager, other, 0);
        REQUIRE(readyCount() == 1);
        REQUIRE(source.unsafe()->readyTiles.front() == other);
        manager.setReady(tileManager, tile, 1);
        REQUIRE(readyCount() == 2);
    }
}

TEST_CASE("Vector ready manager with a single manager") {
    auto scheduler = std::make_shared<TestScheduler>();
    Actor<RecordingSource> source(std::make_shared<Mailbox>(scheduler));
    Tiled2dMapVectorReadyManager manager(source.weakActor<Tiled2dMapSourceReadyInterface>());
    const size_t tileManager = manager.registerManager();
    const auto tile = testTile(0);

    SECTION("no content is ready immediately") {
        manager.didProcessData(tileManager, tile, 0);
        scheduler->drain();
        REQUIRE(source.unsafe()->readyTiles.size() == 1);
    }

    SECTION("content is ready once confirmed") {
        manager.didProcessData(tileManager, tile, 1);
        scheduler->drain();
        REQUIRE(source.unsafe()->readyTiles.empty());
        manager.setReady(tileManager, tile, 1);
        scheduler->drain();
        REQUIRE(source.unsafe()->readyTiles.size() == 1);
    }
}
