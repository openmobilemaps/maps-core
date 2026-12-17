#include "TileGeometryCache.h"
#include "LineGroup2dLayerObject.h"
#include "VectorTileGeometryHandler.h"
#include "CoordinateConversionHelper.h"
#include "CoordinateSystemFactory.h"
#include "GraphicsObjectInterface.h"
#include <catch2/catch_test_macros.hpp>
#include <future>

namespace {
class TestGeometry final : public IndexedGeometryInterface {
};
}

TEST_CASE("Tile geometry sharing preserves mesh compatibility and lifetime") {
    const Coord point(0, 0, 0, 0);
    auto source = std::make_shared<VectorTileGeometryHandler>(RectCoord(point, point), 4096, std::nullopt, nullptr);
    TileGeometryCache cache;
    TileGeometryCache::Key key{TileGeometryCache::Kind::Line};
    key.parts = {{source, 0, 0, 0, 3}, {source, 1, 1, 0, 4}};
    int builds = 0;
    auto build = [&] { ++builds; return std::make_shared<TestGeometry>(); };
    auto original = cache.getOrCreate(key, build);
    CHECK(cache.getOrCreate(key, build) == original);
    CHECK(builds == 1);

    auto different = [&](auto change) {
        auto other = key;
        change(other);
        CHECK(cache.getOrCreate(other, build) != original);
    };
    different([](auto &k) { k.parts[0].style = 2; });
    different([](auto &k) { std::swap(k.parts[0], k.parts[1]); });
    different([](auto &k) { k.parts.pop_back(); });
    different([](auto &k) { k.parts[0].end++; });
    different([](auto &k) { k.cap = LineCapType::ROUND; });
    different([](auto &k) { k.join = LineJoinType::ROUND; });
    different([](auto &k) { k.dotted = true; });
    different([](auto &k) { k.is3d = true; });
    different([](auto &k) { k.subdivision = 32; });
    different([](auto &k) { k.lineWidthSubdivision = 2; });
    different([](auto &k) { k.kind = TileGeometryCache::Kind::Polygon; });
    different([](auto &k) { k.kind = TileGeometryCache::Kind::PolygonPattern; });
    different([&](auto &k) {
        k.parts[0].source = std::make_shared<VectorTileGeometryHandler>(RectCoord(point, point), 4096, std::nullopt, nullptr);
    });

    std::weak_ptr<IndexedGeometryInterface> weak = original;
    original.reset();
    CHECK(weak.expired()); // the cache never keeps GPU allocations alive
    const int previousBuilds = builds;
    original = cache.getOrCreate(key, build);
    CHECK(builds == previousBuilds + 1);
    TileGeometryCache nextTile;
    CHECK(nextTile.getOrCreate(key, build) != original);
}

TEST_CASE("Concurrent style actors allocate a shared mesh only once") {
    TileGeometryCache cache;
    TileGeometryCache::Key key{TileGeometryCache::Kind::Polygon};
    int builds = 0; // protected by the cache's creation lock
    std::vector<std::future<std::shared_ptr<IndexedGeometryInterface>>> jobs;
    for (int i = 0; i < 8; ++i) {
        jobs.push_back(std::async(std::launch::async, [&] {
            return cache.getOrCreate(key, [&] { ++builds; return std::make_shared<TestGeometry>(); });
        }));
    }
    auto resource = jobs[0].get();
    for (size_t i = 1; i < jobs.size(); ++i) CHECK(jobs[i].get() == resource);
    CHECK(builds == 1);
}

namespace {
// A native draw retains its native resource, but not the bridge's C++ shared_ptr.
class WeakBridgeDraw final : public LineGroup2dInterface {
public:
    std::weak_ptr<IndexedGeometryInterface> handle;
    std::shared_ptr<IndexedGeometryInterface> getGeometry() override { return handle.lock(); }
    void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &value) override { handle = value; }
    void setLines(const OwnedBytes &, const OwnedBytes &, const Vec3D &, bool) override {}
    void setTerrainDraped(bool) override {}
    void setTerrainDisplacement(bool, float) override {}
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return nullptr; }
};
}

TEST_CASE("Layer draw retains the bridge handle for a weak geometry cache") {
    TileGeometryCache cache;
    TileGeometryCache::Key key{TileGeometryCache::Kind::Line};
    auto native = std::make_shared<WeakBridgeDraw>();
    auto draw = std::make_unique<LineGroup2dLayerObject>(nullptr, native, nullptr, false);
    auto geometry = cache.getOrCreate(key, [] { return std::make_shared<TestGeometry>(); });
    draw->setGeometry(geometry);
    geometry.reset();
    CHECK_FALSE(native->handle.expired());
    CHECK(cache.getOrCreate(key, [] { return std::make_shared<TestGeometry>(); }) == native->getGeometry());
    draw.reset();
    CHECK(native->handle.expired());
}

TEST_CASE("Line layout is decided for all consumers of a source layer") {
    TileGeometryCache cache({"roads"});
    CHECK_FALSE(cache.compactLineVertices("roads"));
    CHECK(cache.compactLineVertices("contours"));
    CHECK(TileGeometryCache{}.compactLineVertices("roads"));
}

TEST_CASE("Line draws activate a refined mesh only while elevation is present", "[line][terrain]") {
    class Graphics final : public GraphicsObjectInterface {
    public:
        int setups = 0;
        bool ready = false;
        bool isReady() override { return ready; }
        void setup(const std::shared_ptr<RenderingContextInterface> &) override { ++setups; ready = true; }
        void clear() override {}
        void pause() override {}
        void resume(const std::shared_ptr<RenderingContextInterface> &) override {}
        void setIsInverseMasked(bool) override {}
        void setDebugLabel(const std::string &) override {}
        void render(const std::shared_ptr<RenderingContextInterface> &, const RenderPassConfig &, int64_t, int64_t,
                    const Vec3D &, bool, double, bool) override {}
    };
    class Draw final : public LineGroup2dInterface {
    public:
        std::shared_ptr<Graphics> graphics = std::make_shared<Graphics>();
        std::shared_ptr<IndexedGeometryInterface> geometry;
        bool elevated = false;
        float heightOffset = 0;
        std::shared_ptr<IndexedGeometryInterface> getGeometry() override { return geometry; }
        void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &value) override {
            if (geometry != value) graphics->ready = false;
            geometry = value;
        }
        void setLines(const OwnedBytes &, const OwnedBytes &, const Vec3D &, bool) override {}
        void setTerrainDraped(bool) override {}
        void setTerrainDisplacement(bool enabled, float offset) override { elevated = enabled; heightOffset = offset; }
        std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return graphics; }
    };
    const auto converter = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getUnitSphereSystem(), false);
    auto native = std::make_shared<Draw>();
    LineGroup2dLayerObject object(converter, native, nullptr, true);
    auto base = std::make_shared<TestGeometry>(), refined = std::make_shared<TestGeometry>();
    object.setGeometry(base);
    object.setDisplacedGeometry(refined);
    CHECK(native->geometry == base);
    object.setTerrainDisplacement(true, 0, nullptr);
    CHECK(native->elevated);
    CHECK(native->geometry == refined);
    CHECK(native->graphics->setups == 1);
    object.setTerrainDisplacement(true, 10, nullptr);
    CHECK(native->heightOffset == 10);
    CHECK(native->geometry == refined);
    CHECK(native->graphics->setups == 1);
    object.setTerrainDisplacement(false, 0, nullptr);
    CHECK_FALSE(native->elevated);
    CHECK(native->geometry == base);
    CHECK(native->graphics->setups == 2);
    object.setTerrainDisplacement(false, 0, nullptr);
    CHECK(native->graphics->setups == 2);
    object.setTerrainDisplacement(true, 0, nullptr);
    CHECK(native->geometry == refined);
    CHECK(native->graphics->setups == 3);
    object.setTerrainDisplacement(true, 0, nullptr);
    CHECK(native->geometry == refined);
    CHECK(native->graphics->setups == 3);
}
