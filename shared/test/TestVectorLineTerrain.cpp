#include "Tiled2dMapVectorLineTile.h"
#include "Tiled2dMapVectorLayer.h"
#include "Tiled2dMapElevationProvider.h"
#include "CoordinateSystemFactory.h"
#include "Epsg3857Tiled2dMapLayerConfig.h"
#include "GraphicsObjectInterface.h"
#include "LineVertex.h"
#include "OwnedBytesDestructor.h"
#include "SceneInterface.h"
#include "MapScene.h"
#include "ShaderFactoryInterface.h"
#include "ShaderProgramInterface.h"
#include "TessellationSettings.h"
#include "helper/CameraTestRenderingContext.h"
#include "helper/StubGraphicsFactory.h"
#include "helper/TestScheduler.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace {
struct Geometry final : IndexedGeometryInterface {
    int vertices, indices, stride;
    Geometry(const OwnedBytes &vertices, const OwnedBytes &indices)
        : vertices(vertices.elementCount), indices(indices.elementCount), stride(vertices.bytesPerElement) {}
};

struct Draw final : LineGroup2dInterface, GraphicsObjectInterface, std::enable_shared_from_this<Draw> {
    std::shared_ptr<Geometry> geometry;
    int uploads = 0, setups = 0;
    bool ready = false, elevated = false;
    std::shared_ptr<IndexedGeometryInterface> getGeometry() override { return geometry; }
    void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &value) override {
        if (geometry != value) ready = false;
        geometry = std::dynamic_pointer_cast<Geometry>(value);
    }
    void setLines(const OwnedBytes &vertices, const OwnedBytes &indices, const Vec3D &, bool) override {
        geometry = std::make_shared<Geometry>(vertices, indices);
        OwnedBytesDestructor::free(vertices);
        OwnedBytesDestructor::free(indices);
        ++uploads;
        ready = false;
    }
    void setTerrainDraped(bool) override {}
    void setTerrainDisplacement(bool enabled, float) override { elevated = enabled; }
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return shared_from_this(); }
    bool isReady() override { return ready; }
    void setup(const std::shared_ptr<RenderingContextInterface> &) override { ++setups; ready = true; }
    void clear() override { ready = false; }
    void pause() override { ready = false; }
    void resume(const std::shared_ptr<RenderingContextInterface> &context) override { setup(context); }
    void setIsInverseMasked(bool) override {}
    void setDebugLabel(const std::string &) override {}
    void render(const std::shared_ptr<RenderingContextInterface> &, const RenderPassConfig &, int64_t, int64_t,
                const Vec3D &, bool, double, bool) override {}
};

struct GraphicsFactory final : StubGraphicsFactory {
    std::vector<std::shared_ptr<Draw>> draws;
    std::shared_ptr<LineGroup2dInterface> createLineGroup(const std::shared_ptr<ShaderProgramInterface> &) override {
        auto draw = std::make_shared<Draw>();
        draws.push_back(draw);
        return draw;
    }
};

struct Program final : ShaderProgramInterface {
    std::string getProgramName() override { return "line-terrain-test"; }
    void setupProgram(const std::shared_ptr<RenderingContextInterface> &) override {}
    void preRender(const std::shared_ptr<RenderingContextInterface> &, bool) override {}
    void setBlendMode(BlendMode) override {}
    bool usesModelMatrix() override { return false; }
};

struct Shader final : LineGroupShaderInterface {
    std::shared_ptr<Program> program = std::make_shared<Program>();
    void setGradient(const SharedBytes &) override {}
    void setLineTrim(const SharedBytes &) override {}
    void setStyles(const SharedBytes &) override {}
    void setDashingScaleFactor(float) override {}
    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override { return program; }
};

struct ShaderFactory final : ShaderFactoryInterface {
    std::shared_ptr<LineGroupShaderInterface> createLineGroupShader() override { return std::make_shared<Shader>(); }
    std::shared_ptr<LineGroupShaderInterface> createUnitSphereLineGroupShader() override { return std::make_shared<Shader>(); }
    std::shared_ptr<LineGroupShaderInterface> createSimpleLineGroupShader() override { return std::make_shared<Shader>(); }
    std::shared_ptr<LineGroupShaderInterface> createUnitSphereSimpleLineGroupShader() override { return std::make_shared<Shader>(); }
    std::shared_ptr<AlphaShaderInterface> createAlphaShader() override { return {}; }
    std::shared_ptr<AlphaShaderInterface> createUnitSphereAlphaShader() override { return {}; }
    std::shared_ptr<AlphaInstancedShaderInterface> createAlphaInstancedShader() override { return {}; }
    std::shared_ptr<AlphaInstancedShaderInterface> createUnitSphereAlphaInstancedShader() override { return {}; }
    std::shared_ptr<ColorShaderInterface> createUnitSphereColorShader() override { return {}; }
    std::shared_ptr<ColorShaderInterface> createColorShader() override { return {}; }
    std::shared_ptr<ColorShaderInterface> createPolygonTessellatedShader(bool) override { return {}; }
    std::shared_ptr<ColorCircleShaderInterface> createColorCircleShader() override { return {}; }
    std::shared_ptr<ColorCircleShaderInterface> createUnitSphereColorCircleShader() override { return {}; }
    std::shared_ptr<PolygonGroupShaderInterface> createPolygonGroupShader(bool, bool) override { return {}; }
    std::shared_ptr<PolygonGroupShaderInterface> createPolygonExtrusionGroupShader(bool) override { return {}; }
    std::shared_ptr<PolygonGroupShaderInterface> createPolygonExtrusionPatternGroupShader(bool) override { return {}; }
    std::shared_ptr<PolygonPatternGroupShaderInterface> createPolygonPatternGroupShader(bool, bool) override { return {}; }
    std::shared_ptr<TextShaderInterface> createTextShader() override { return {}; }
    std::shared_ptr<TextInstancedShaderInterface> createTextInstancedShader() override { return {}; }
    std::shared_ptr<TextInstancedShaderInterface> createUnitSphereTextInstancedShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createRasterShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createUnitSphereRasterShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createQuadTessellatedShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createQuadTessellatedDisplacedShader() override { return {}; }
    std::shared_ptr<ColorShaderInterface> createQuadTessellatedDisplacedColorShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createRasterSamplingVisualizationShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createUnitSphereRasterSamplingVisualizationShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createQuadTessellatedSamplingVisualizationShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createQuadTessellatedDisplacedSamplingVisualizationShader() override { return {}; }
    std::shared_ptr<StretchShaderInterface> createStretchShader() override { return {}; }
    std::shared_ptr<StretchInstancedShaderInterface> createStretchInstancedShader(bool) override { return {}; }
    std::shared_ptr<ColorShaderInterface> createIcosahedronColorShader() override { return {}; }
    std::shared_ptr<MeshLitShaderInterface> createMeshLitShader() override { return {}; }
    std::shared_ptr<SphereEffectShaderInterface> createSphereEffectShader() override { return {}; }
    std::shared_ptr<SkySphereShaderInterface> createSkySphereShader() override { return {}; }
    std::shared_ptr<SkySphereShaderInterface> createSkySphereLocalShader() override { return {}; }
    std::shared_ptr<ElevationInterpolationShaderInterface> createElevationInterpolationShader() override { return {}; }
    std::shared_ptr<TerrainHeightFieldBlitShaderInterface> createTerrainHeightFieldBlitShader() override { return {}; }
};

struct Layer final : Tiled2dMapVectorLayer {
    Layer() : Tiled2dMapVectorLayer("terrain-test", std::nullopt, {}, nullptr) {}
    void attachTerrain(const std::shared_ptr<Tiled2dMapElevationProvider> &provider) {
        std::atomic_store(&sharedElevationProvider, provider);
    }
};

struct Ready final : ActorObject, Tiled2dMapVectorLayerTileCallbackInterface {
    void tileIsReady(const Tiled2dMapVersionedTileInfo &, const std::string &,
                     const WeakActor<Tiled2dMapVectorTile> &) override {}
    void tileIsInteractable(const std::string &) override {}
};
} // namespace

TEST_CASE("Vector lines activate refinement before initial setup or after terrain attachment", "[line][terrain][line-width]") {
    const bool is3d = GENERATE(false, true);
    const bool fullVertices = GENERATE(false, true);
    const bool vertical = GENERATE(false, true);
    const bool terrainInitiallyEnabled = GENERATE(false, true);
    CAPTURE(is3d, fullVertices, terrainInitiallyEnabled, vertical);
    auto factory = std::make_shared<GraphicsFactory>();
    auto scene = SceneInterface::create(factory, std::make_shared<ShaderFactory>(), std::make_shared<CameraTestRenderingContext>());
    auto scheduler = std::make_shared<TestScheduler>();
    auto map = std::make_shared<MapScene>(scene, MapConfig(is3d ? CoordinateSystemFactory::getUnitSphereSystem()
                                                             : CoordinateSystemFactory::getEpsg3857System()), scheduler, 160, is3d);
    auto layer = std::make_shared<Layer>();
    REQUIRE_FALSE(layer->getElevationProvider());
    const auto attachTerrain = [&] {
        layer->attachTerrain(std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), 1.0,
                                                                        RasterDemEncoding::TERRARIUM));
    };
    if (terrainInitiallyEnabled) attachTerrain();
    auto cache = std::make_shared<TileGeometryCache>(fullVertices ? std::set<std::string>{"roads"} : std::set<std::string>{});
    LineVectorStyle style;
    style.lineVertical = vertical;
    auto description = std::make_shared<LineVectorLayerDescription>("line", "source", "roads", 0, 22, 0, 22,
                                                                  nullptr, style, std::nullopt, nullptr, false, false, 1);
    const RectCoord bounds(Coord(4326, -5, 5, 0), Coord(4326, 5, -5, 0));
    const Tiled2dMapVersionedTileInfo tileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 1);
    auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::LINESTRING, FeatureContext::mapType{}, 1);
    auto source = std::make_shared<GeoJsonGeometry>(feature,
        std::vector<std::vector<Coord>>{{Coord(4326, -1, 0, 0), Coord(4326, 1, 0, 0)}},
        std::vector<std::vector<std::vector<Coord>>>{});
    auto geometry = std::make_shared<VectorTileGeometryHandler>(source, bounds, map->getCoordinateConverterHelper());
    auto data = std::make_shared<std::vector<Tiled2dMapVectorTileInfo::FeatureTuple>>();
    data->emplace_back(feature, geometry);
    Actor<Ready> ready(std::make_shared<Mailbox>(scheduler));
    const auto createTile = [&] {
        Actor<Tiled2dMapVectorLineTile> actor(std::make_shared<Mailbox>(scheduler), map, layer, tileInfo,
            ready.weakActor<Tiled2dMapVectorLayerTileCallbackInterface>(), description,
            std::make_shared<Epsg3857Tiled2dMapLayerConfig>("source", ""), nullptr);
        actor.unsafe()->setGeometryCache(cache);
        if (terrainInitiallyEnabled) actor.unsafe()->updateTerrainDisplacement(true);
        actor.unsafe()->setVectorTileData(data);
        scheduler->drain();
        return actor;
    };
    auto first = createTile();
    auto second = createTile();
    REQUIRE(factory->draws.size() == 2);
    const auto draw = factory->draws.front(); // a copy: rebuilt tiles append draws
    CHECK(draw->setups == 1);
    CHECK(factory->draws.back()->setups == 1);
    if (terrainInitiallyEnabled) {
        CHECK(draw->elevated);
        first.unsafe()->updateTerrainDisplacement(false);
        second.unsafe()->updateTerrainDisplacement(false);
    }
    const auto base = draw->geometry;
    REQUIRE(base);
    CHECK(factory->draws.back()->geometry == base);
    CHECK_FALSE(draw->elevated);
    CHECK(draw->ready);
    const int uploads = draw->uploads;
    CHECK(factory->draws.back()->uploads == 0); // Both meshes are shared across style actors.

    // Without terrain at load time, lines keep at most 2 segments per tile width.
    const int32_t undisplacedSegments = is3d ? 1 << sphereSubdivisionFactor(10.0 * M_PI / 180.0, 1, sphereTileScreenPixels(0.0, 1.0, 1.0)) : 2;
    CHECK(first.unsafe()->getTerrainMeshSegments() == (terrainInitiallyEnabled && is3d ? 32 : undisplacedSegments));

    // Dispatch the same update used for already-loaded tiles when terrain is attached.
    if (!terrainInitiallyEnabled) attachTerrain();
    first.unsafe()->updateTerrainDisplacement(true);
    second.unsafe()->updateTerrainDisplacement(true);
    // 3D tiles loaded without terrain prepared no displaced mesh: they are rebuilt on the tile worker
    // with the terrain density, replacing their draws.
    const bool rebuilt = is3d && !terrainInitiallyEnabled;
    if (rebuilt) {
        CHECK(draw->geometry == base);
        scheduler->drain();
        REQUIRE(factory->draws.size() == 4);
    }
    const auto active = rebuilt ? factory->draws[2] : draw;
    const auto refined = active->geometry;
    REQUIRE(refined);
    CHECK(active->elevated);
    CHECK(active->ready);
    CHECK(first.unsafe()->getTerrainMeshSegments() == (is3d ? 32 : 2));
    if (is3d && !vertical && DISPLACED_LINE_SUBDIVISION_FACTOR > 0) {
        CHECK(refined != base);
        CHECK(refined->indices > base->indices);
        CHECK(refined->vertices > base->vertices);
        CHECK(refined->stride == int(fullVertices ? sizeof(PackedLineVertex3d) : sizeof(SimpleLineVertex3d)));
    } else if (!rebuilt) {
        CHECK(refined == base);
    }
    CHECK(factory->draws.back()->geometry == refined);
    const int setups = active->setups;
    const int activeUploads = active->uploads;
    first.unsafe()->updateTerrainDisplacement(true);
    CHECK(active->setups == setups);
    first.unsafe()->updateTerrainDisplacement(false);
    CHECK_FALSE(active->elevated);
    const auto activeBase = active->geometry;
    if (!rebuilt) {
        CHECK(activeBase == base);
    }
    first.unsafe()->updateTerrainDisplacement(true);
    CHECK(active->geometry == refined);
    CHECK(active->uploads == activeUploads); // Activation never rebuilds or uploads geometry.
    CHECK(draw->uploads == uploads);
    CHECK(factory->draws.back()->uploads == 0);

    if (is3d) {
        // Changing only orientation must rebuild, even with the same used keys
        // and an already-full shader (for example a dashed or anchored line).
        auto changed = std::shared_ptr<LineVectorLayerDescription>(
            static_cast<LineVectorLayerDescription *>(description->clone().release()));
        changed->style.lineVertical = !vertical;
        first.unsafe()->updateVectorLayerDescription(changed, data);
        scheduler->drain();
        REQUIRE(factory->draws.size() == (rebuilt ? 5 : 3));
        CHECK(factory->draws.back()->geometry != refined);
        CHECK(factory->draws.back()->ready);
    }
}
