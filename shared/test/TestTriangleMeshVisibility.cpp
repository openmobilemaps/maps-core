#include "TriangleMeshLayer.h"
#include "CoordinateSystemFactory.h"
#include "MapScene.h"
#include "helper/CameraTestRenderingContext.h"
#include "helper/StubGraphicsFactory.h"
#include "helper/TestScheduler.h"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace {
struct Graphics final : GraphicsObjectInterface {
    bool isReady() override { return true; }
    void setup(const std::shared_ptr<RenderingContextInterface> &) override {}
    void clear() override {}
    void pause() override {}
    void resume(const std::shared_ptr<RenderingContextInterface> &) override {}
    void setIsInverseMasked(bool) override {}
    void setDebugLabel(const std::string &) override {}
    void render(const std::shared_ptr<RenderingContextInterface> &, const RenderPassConfig &, int64_t, int64_t,
                const Vec3D &, bool, double, bool) override {}
};

struct Mesh final : TriangleMeshInterface {
    int uploads = 0;
    std::shared_ptr<Graphics> graphics = std::make_shared<Graphics>();
    void setVertices(const SharedBytes &, const SharedBytes &, const Vec3D &) override { ++uploads; }
    void setOrigin(const Vec3D &) override {}
    void loadTexture(const std::shared_ptr<RenderingContextInterface> &, const std::shared_ptr<TextureHolderInterface> &) override {}
    void loadTextureMap(const std::shared_ptr<RenderingContextInterface> &, TriangleMeshTextureKind,
                        const std::shared_ptr<TextureHolderInterface> &) override {}
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return graphics; }
};

struct Shader final : MeshLitShaderInterface {
    void setColor(float, float, float, float) override {}
    void setShadingParameters(const MeshShadingParameters &) override {}
    void setSunPosition(const Vec3D &) override {}
    void setCameraPosition(const Vec3D &) override {}
    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override { return {}; }
};

struct ShaderFactory final : ShaderFactoryInterface {
    std::shared_ptr<LineGroupShaderInterface> createLineGroupShader() override { return {}; }
    std::shared_ptr<LineGroupShaderInterface> createUnitSphereLineGroupShader() override { return {}; }
    std::shared_ptr<LineGroupShaderInterface> createSimpleLineGroupShader() override { return {}; }
    std::shared_ptr<LineGroupShaderInterface> createUnitSphereSimpleLineGroupShader() override { return {}; }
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
    std::shared_ptr<MeshLitShaderInterface> createMeshLitShader() override { return std::make_shared<Shader>(); }
    std::shared_ptr<SphereEffectShaderInterface> createSphereEffectShader() override { return {}; }
    std::shared_ptr<SkySphereShaderInterface> createSkySphereShader() override { return {}; }
    std::shared_ptr<SkySphereShaderInterface> createSkySphereLocalShader() override { return {}; }
    std::shared_ptr<ElevationInterpolationShaderInterface> createElevationInterpolationShader() override { return {}; }
    std::shared_ptr<TerrainHeightFieldBlitShaderInterface> createTerrainHeightFieldBlitShader() override { return {}; }
};

struct Composite final : RenderTargetCompositeInterface {
    std::shared_ptr<Graphics> graphics = std::make_shared<Graphics>();
    void setSourceRenderTarget(const std::shared_ptr<RenderTargetInterface> &) override {}
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return graphics; }
};

struct Target final : RenderTargetInterface {
    std::shared_ptr<OpenGlRenderTargetInterface> asGlRenderTargetInterface() override { return {}; }
    void setCached(bool) override {}
    void invalidate() override {}
    bool needsRender() override { return true; }
    void didRender() override {}
    std::shared_ptr<TextureHolderInterface> getTexture(const Vec2I &) override { return {}; }
};

struct Context final : CameraTestRenderingContext {
    std::shared_ptr<RenderTargetInterface> getCreateOffscreenRenderTarget(const std::string &) override {
        return std::make_shared<Target>();
    }
};

struct Factory final : StubGraphicsFactory {
    bool offscreen;
    std::vector<std::shared_ptr<Mesh>> meshes;
    explicit Factory(bool offscreen) : offscreen(offscreen) {}
    std::shared_ptr<TriangleMeshInterface> createTriangleMesh(const std::shared_ptr<ShaderProgramInterface> &) override {
        auto mesh = std::make_shared<Mesh>();
        meshes.push_back(mesh);
        return mesh;
    }
    std::shared_ptr<RenderTargetCompositeInterface> createRenderTargetComposite() override {
        return offscreen ? std::make_shared<Composite>() : nullptr;
    }
};

struct Fixture {
    const bool offscreen;
    std::shared_ptr<Factory> factory;
    std::shared_ptr<MapScene> map;
    std::shared_ptr<TriangleMeshLayer> layer = std::make_shared<TriangleMeshLayer>(nullptr);

    explicit Fixture(bool offscreen) : offscreen(offscreen), factory(std::make_shared<Factory>(offscreen)) {
        auto scene = SceneInterface::create(factory, std::make_shared<ShaderFactory>(), std::make_shared<Context>());
        map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                         std::make_shared<TestScheduler>(), 62, true);
        layer->onAdded(map, 0);
    }

    static TriangleMeshDescription description(const std::string &identifier, float alpha) {
        return {identifier, "", TriangleMeshFormat::OBJ, Coord(4326, 8, 46, 1000), 24,
                TriangleMeshUpAxis::Z_UP, Color(1, 0, 0, alpha)};
    }

    std::shared_ptr<Mesh> add(const std::string &identifier, float alpha) {
        layer->addFromData(description(identifier, alpha),
                           djinni::DataRef(std::string("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n")));
        return factory->meshes.back();
    }

    void checkPasses(const std::vector<std::shared_ptr<Mesh>> &expected) {
        const auto passes = layer->buildRenderPasses();
        if (expected.empty()) {
            REQUIRE(passes.empty());
            return;
        }
        REQUIRE(passes.size() == (offscreen ? 3 : 1));
        // Offscreen rendering must exclude invisible meshes from both color and depth.
        for (size_t i = 0; i < (offscreen ? 2 : 1); ++i) {
            const auto objects = passes[i]->getRenderObjects();
            REQUIRE(objects.size() == expected.size());
            for (const auto &mesh : expected) {
                CHECK(std::any_of(objects.begin(), objects.end(), [&](const auto &object) {
                    return object->getGraphicsObject() == mesh->graphics;
                }));
            }
        }
    }
};
} // namespace

TEST_CASE("Transparent mesh descriptions never enter color or depth passes", "[triangle-mesh][visibility]") {
    Fixture fixture(GENERATE(false, true));
    const auto selected = fixture.add("selected", 0);
    fixture.checkPasses({});
    const auto endpoint = fixture.add("endpoint", 1);
    fixture.checkPasses({endpoint});

    for (float alpha : {0.000001f, 0.6f, 1.0f}) {
        fixture.layer->add(Fixture::description("selected", alpha));
        fixture.checkPasses({selected, endpoint});
    }
    fixture.layer->add(Fixture::description("selected", 0));
    fixture.checkPasses({endpoint});
    CHECK(fixture.factory->meshes.size() == 2);
}

TEST_CASE("Mesh and layer alpha changes rebuild color and depth visibility", "[triangle-mesh][visibility]") {
    Fixture fixture(GENERATE(false, true));
    const auto first = fixture.add("first", 1);
    const auto second = fixture.add("second", 0.6f);
    const auto uploads = first->uploads;
    fixture.checkPasses({first, second});

    fixture.layer->setColor("first", Color(1, 0, 0, 0));
    fixture.checkPasses({second});
    fixture.layer->setAlpha(0);
    fixture.checkPasses({});
    fixture.layer->setColor("first", Color(1, 0, 0, 0.5f));
    fixture.checkPasses({});
    fixture.layer->setAlpha(0.5f);
    fixture.checkPasses({first, second});
    fixture.layer->setColor("second", Color(1, 0, 0, 0));
    fixture.checkPasses({first});
    fixture.layer->setAlpha(0);
    fixture.checkPasses({});
    fixture.layer->setAlpha(1);
    fixture.checkPasses({first});
    CHECK(fixture.factory->meshes.size() == 2);
    CHECK(first->uploads == uploads);
}

TEST_CASE("Mesh visibility recovers after alpha updates while the layer is hidden", "[triangle-mesh][visibility]") {
    Fixture fixture(GENERATE(false, true));
    const auto mesh = fixture.add("mesh", 1);
    fixture.layer->hide();
    fixture.layer->setAlpha(0);
    fixture.layer->setAlpha(1);
    fixture.checkPasses({});
    fixture.layer->show();
    fixture.checkPasses({mesh});
}
