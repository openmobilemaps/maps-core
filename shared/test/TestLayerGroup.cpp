#include <catch2/generators/catch_generators.hpp>
#include "LayerGroupInterface.h"
#include "MapInterface.h"
#include "SimpleTouchInterface.h"
#include "TouchEvent.h"
#include "TouchHandlerInterface.h"
#include "DefaultTouchHandler.h"
#include "SimpleLayerInterface.h"
#include "RenderPass.h"
#include "Renderer.h"
#include "RenderObject.h"
#include "ComputePass.h"
#include "MapConfig.h"
#include "CoordinateSystemFactory.h"
#include "CoordinateSystemIdentifiers.h"
#include "MapCameraInterface.h"
#include "CameraInterface.h"
#include "GraphicsObjectFactoryInterface.h"
#include "ShaderFactoryInterface.h"
#include "AlphaShaderInterface.h"
#include "Quad2dInterface.h"
#include "Polygon2dInterface.h"
#include "TextureHolderInterface.h"
#include "RenderTargetInterface.h"
#include "TerrainHeightField.h"
#include "Tiled2dMapVectorBackgroundSubLayer.h"
#include "PolygonGroup2dInterface.h"
#include "PolygonGroupShaderInterface.h"
#include "MapTerrain.h"
#include "TerrainHeightFieldBlitShaderInterface.h"
#include "RasterShaderInterface.h"
#include "Tiled2dMapElevationProvider.h"
#include "Tiled2dMapVectorSourceRasterTileDataManager.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "Epsg3857Tiled2dMapLayerConfig.h"
#include "TerrainGeometryLayer.h"
#include "DefaultTiled2dMapLayerConfigs.h"
#include "ShaderProgramInterface.h"
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <atomic>
#include <thread>
#include <limits>
#include "helper/TestScheduler.h"
#include "Tiled2dMapVectorPolygonExtrusionTile.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "Epsg3857Tiled2dMapLayerConfig.h"

namespace {
class Texture final : public TextureHolderInterface {
public:
    explicit Texture(int32_t side = 0) : side(side) {}
    int32_t side;
    int32_t getImageWidth() override { return {}; }
    int32_t getImageHeight() override { return {}; }
    int32_t getTextureWidth() override { return side; }
    int32_t getTextureHeight() override { return side; }
    int32_t attachToGraphics() override { return {}; }
    djinni::DataRef getRetainedTextureRgbaBytes() override { return djinni::DataRef(0); }
    ::djinni::DataRef getTextureRgbaBytes() override { return djinni::DataRef(size_t(0)); }
    void clearFromGraphics() override {  }
};

class Target final : public RenderTargetInterface {
public:
    bool dirty = true;
    bool failTexture = false;
    int invalidations = 0;
    std::shared_ptr<TextureHolderInterface> texture = std::make_shared<Texture>();
    std::shared_ptr<OpenGlRenderTargetInterface> asGlRenderTargetInterface() override { return {}; }
    void setCached(bool cached) override {  }
    void invalidate() override { dirty = true; ++invalidations; }
    bool needsRender() override { return dirty; }
    void didRender() override { dirty = false; }
    std::shared_ptr<::TextureHolderInterface> getTexture(const ::Vec2I & size) override { return failTexture ? nullptr : texture; }
};

class Context final : public RenderingContextInterface {
public:
    Vec2I size{100, 100};
    std::map<std::string, std::shared_ptr<Target>> targets;
    std::vector<Vec2I> terrainTargetSizes;
    std::vector<RectD> terrainWindows;
    bool failTarget = false;
    bool supportsTerrainTargets = false;
    int terrainTargetRequests = 0;
    int terrainFieldClears = 0;
    std::vector<int32_t> stencilClears;
    void onSurfaceCreated() override {  }
    void setViewportSize(const ::Vec2I & size) override { this->size = size; }
    ::Vec2I getViewportSize() override { return size; }
    void setBackgroundColor(const ::Color & color) override {  }
    void setCulling(RenderingCullMode mode) override {  }
    void setupDrawFrame(int64_t vpMatrix, const ::Vec3D & origin, double screenPixelAsRealMeterFactor, const LogarithmicDepthSettings & logarithmicDepthSettings) override {  }
    void prepareDepthTexture() override {  }
    bool setDepthTestTarget(const std::shared_ptr<RenderTargetInterface> & target) override { return {}; }
    ::djinni::DataRef getDepthSnapshotData() override { return djinni::DataRef(size_t(0)); }
    ::Vec2I getDepthSnapshotSize() override { return {0, 0}; }
    void preRenderStencilMask() override {  }
    void postRenderStencilMask() override {  }
    void clearStencilMask(int32_t clearMask) override { stencilClears.push_back(clearMask); }
    void setupStencilWriteMask(int32_t writeMask, int32_t reference) override {  }
    void applyScissorRect(const std::optional<::RectI> & scissorRect) override {  }
    std::shared_ptr<RenderTargetInterface> getCreateOffscreenRenderTarget(const std::string & name) override { if (failTarget) return nullptr; auto &target = targets[name]; if (!target) target = std::make_shared<Target>(); return target; }
    std::shared_ptr<RenderTargetInterface> getCreateTerrainHeightFieldTarget(const std::string & name, const Vec2I & size) override {
        ++terrainTargetRequests;
        if (!supportsTerrainTargets) return {};
        terrainTargetSizes.push_back(size);
        auto &target = targets[name];
        if (!target) target = std::make_shared<Target>();
        return target;
    }
    void setTerrainHeightField(const std::vector<std::shared_ptr<TextureHolderInterface>> &textures, const std::vector<RectD> & windows, float) override { terrainWindows = windows; if (textures.empty()) ++terrainFieldClears; }
    void deleteOffscreenRenderTarget(const std::string & name) override { targets.erase(name); }
    std::vector< std::shared_ptr<RenderTargetInterface>> getOffscreenRenderTargets() override { return {}; }
    std::shared_ptr<OpenGlRenderingContextInterface> asOpenGlRenderingContext() override { return {}; }
};

class Quad : public Quad2dInterface, public GraphicsObjectInterface, public MaskingObjectInterface, public std::enable_shared_from_this<Quad> {
public:
    bool ready = false;
    bool accepts3d = false;
    bool terrainDisplaced = false;
    std::shared_ptr<TextureHolderInterface> loadedTexture;
    int clears = 0;
    void renderAsMask(const std::shared_ptr<RenderingContextInterface> &, const RenderPassConfig &, int64_t, int64_t, const Vec3D &, double, bool) override {}
    void setFrame(const ::Quad3dD &, const ::RectD &, const ::Vec3D & origin, bool is3d) override { if (!accepts3d) { CHECK_FALSE(is3d); CHECK(origin.x == 0); } }
    void setTextureProjection(TextureProjection projection) override {  }
    void setSubdivisionFactor(int32_t factor) override {  }
    void setMinMagFilter(TextureFilterType filterType) override {  }
    void loadTexture(const std::shared_ptr<::RenderingContextInterface> & context, const std::shared_ptr<TextureHolderInterface> & textureHolder) override { loadedTexture = textureHolder; }
    void loadTextures(const std::shared_ptr<::RenderingContextInterface> & context, const std::shared_ptr<TextureHolderInterface> & textureHolder, const std::shared_ptr<TextureHolderInterface> & lookupHolder) override { loadedTexture = textureHolder; }
    void setTerrainDisplacement(bool enabled, float) override { terrainDisplaced = enabled; }
    void removeTexture() override {  }
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return shared_from_this(); }
    std::shared_ptr<MaskingObjectInterface> asMaskingObject() override { return {}; }
    bool isReady() override { return ready; }
    void setup(const std::shared_ptr<::RenderingContextInterface> & context) override { ready = true; }
    void clear() override { ready = false; ++clears; }
    void pause() override {  }
    void resume(const std::shared_ptr<::RenderingContextInterface> & context) override {  }
    void setIsInverseMasked(bool inversed) override {  }
    void setDebugLabel(const std::string & label) override {  }
    void render(const std::shared_ptr<::RenderingContextInterface> & context, const ::RenderPassConfig & renderPass, int64_t vpMatrix, int64_t mMatrix, const ::Vec3D & origin, bool isMasked, double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) override {  }
};

class Polygon final : public Quad, public PolygonGroup2dInterface {
public:
    std::shared_ptr<IndexedGeometryInterface> getGeometry() override { return {}; }
    void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &) override {}
    void setVertices(const SharedBytes &, const SharedBytes &, const Vec3D &) override {}
    void setTerrainDisplacement(bool enabled, float offset) override { Quad::setTerrainDisplacement(enabled, offset); }
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return Quad::asGraphicsObject(); }
    std::shared_ptr<MaskingObjectInterface> asMaskingObject() override { return {}; }
};

class TessellatedMask final : public Quad, public Polygon2dInterface {
public:
    int32_t vertexFloats = 0;
    std::vector<float> vertexData;
    int32_t indexCount = 0;
    int32_t subdivision = 0;
    void setScreenSpaceDepthTestEnabled(bool) override {}
    void setVertices(const SharedBytes &vertices, const SharedBytes &indices, const Vec3D &, bool) override {
        vertexFloats = vertices.elementCount;
        vertexData.clear();
        if (vertices.elementCount > 0) {
            const auto data = reinterpret_cast<const float *>(vertices.address);
            vertexData.assign(data, data + vertices.elementCount);
        }
        indexCount = indices.elementCount;
    }
    void setSubdivisionFactor(int32_t factor) override { subdivision = factor; }
    void setTerrainDisplacement(bool enabled, float offset) override { Quad::setTerrainDisplacement(enabled, offset); }
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return Quad::asGraphicsObject(); }
    std::shared_ptr<MaskingObjectInterface> asMaskingObject() override { return shared_from_this(); }
};

class TexturedPolygonProbe final : public Quad, public TexturedPolygonInterface {
public:
    int geometryUpdates = 0;
    int indexCount = 0;
    int32_t subdivision = 0;
    void setVertices(const SharedBytes &, const SharedBytes &indices, const Vec3D &, bool) override {
        ++geometryUpdates;
        indexCount = indices.elementCount;
    }
    void setTextureProjection(TextureProjection projection) override { Quad::setTextureProjection(projection); }
    void setSubdivisionFactor(int32_t factor) override { subdivision = factor; }
    void setMinMagFilter(TextureFilterType filterType) override { Quad::setMinMagFilter(filterType); }
    void loadTexture(const std::shared_ptr<RenderingContextInterface> &context,
                     const std::shared_ptr<TextureHolderInterface> &textureHolder) override {
        Quad::loadTexture(context, textureHolder);
    }
    void loadTextures(const std::shared_ptr<RenderingContextInterface> &context,
                      const std::shared_ptr<TextureHolderInterface> &textureHolder,
                      const std::shared_ptr<TextureHolderInterface> &lookupHolder) override {
        Quad::loadTextures(context, textureHolder, lookupHolder);
    }
    void setTerrainDisplacement(bool enabled, float offset) override { Quad::setTerrainDisplacement(enabled, offset); }
    void removeTexture() override { Quad::removeTexture(); }
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return Quad::asGraphicsObject(); }
};

class GraphicsFactory final : public GraphicsObjectFactoryInterface {
public:
    std::vector<std::shared_ptr<Quad>> quads;
    std::vector<std::shared_ptr<TessellatedMask>> tessellatedMasks;
    std::vector<std::shared_ptr<TexturedPolygonProbe>> texturedPolygons;
    bool tessellation = false;
    bool failDisplacedQuad = false;
    int tessellatedQuadRequests = 0;
    int displacedQuadRequests = 0;
    bool supportsHardwareTessellation() override { return tessellation; }
    bool supportsTextureDecoding() override { return false; }
    std::shared_ptr<TextureHolderInterface> decodeTexture(const ::djinni::DataRef & data, bool retainCpuPixels) override { return {}; }
    std::shared_ptr<MutableTextureHolderInterface> createMutableTextureHolder(const ::djinni::DataRef & rgbaBytes, int32_t width, int32_t height) override { return {}; }
    std::shared_ptr<Quad2dInterface> createQuad(const std::shared_ptr<::ShaderProgramInterface> & shader) override { auto quad = std::make_shared<Quad>(); quad->accepts3d = tessellation || shader != nullptr; quads.push_back(quad); return quad; }
    std::shared_ptr<TexturedPolygonInterface> createTexturedPolygon(const std::shared_ptr<::ShaderProgramInterface> & shader) override {
        auto polygon = std::make_shared<TexturedPolygonProbe>();
        texturedPolygons.push_back(polygon);
        return polygon;
    }
    std::shared_ptr<Quad2dInterface> createQuadTessellated(const std::shared_ptr<::ShaderProgramInterface> & shader) override { ++tessellatedQuadRequests; return createQuad(shader); }
    std::shared_ptr<Quad2dInterface> createQuadTessellatedDisplaced(const std::shared_ptr<::ShaderProgramInterface> & shader) override { ++displacedQuadRequests; return tessellation && !failDisplacedQuad ? createQuad(shader) : nullptr; }
    std::shared_ptr<Polygon2dInterface> createPolygon(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
    std::shared_ptr<Polygon2dInterface> createPolygonTessellated(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
    std::shared_ptr<IcosahedronInterface> createIcosahedronObject(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
    std::shared_ptr<TriangleMeshInterface> createTriangleMesh(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
    std::shared_ptr<RenderTargetCompositeInterface> createRenderTargetComposite() override { return {}; }
    std::shared_ptr<Quad2dInstancedInterface> createQuadInstanced(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
    std::shared_ptr<Quad2dStretchedInstancedInterface> createQuadStretchedInstanced(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
    std::shared_ptr<LineGroup2dInterface> createLineGroup(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
    std::shared_ptr<PolygonGroup2dInterface> createPolygonGroup(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return std::make_shared<Polygon>(); }
    std::shared_ptr<PolygonPatternGroup2dInterface> createPolygonPatternGroup(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
    std::shared_ptr<PolygonExtrusionPatternGroup2dInterface> createPolygonExtrusionPatternGroup(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
    std::shared_ptr<Quad2dInterface> createQuadMask(bool is3d) override { return {}; }
    std::shared_ptr<Polygon2dInterface> createPolygonMask(bool is3d) override { return {}; }
    std::shared_ptr<Polygon2dInterface> createPolygonMaskTessellated(bool is3d) override {
        auto result = std::make_shared<TessellatedMask>();
        tessellatedMasks.push_back(result);
        return result;
    }
    std::shared_ptr<TextInterface> createText(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
    std::shared_ptr<TextInstancedInterface> createTextInstanced(const std::shared_ptr<::ShaderProgramInterface> & shader) override { return {}; }
};

class AlphaShader final : public AlphaShaderInterface {
public:
    void updateAlpha(float value) override {  }
    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override { return {}; }
};

class BlitShader final : public TerrainHeightFieldBlitShaderInterface {
public:
    void setWindow(const RectD &) override {}
    void setDecode(const Vec3F &, float) override {}
    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override { return {}; }
};

class TestProgram final : public ShaderProgramInterface {
public:
    std::string getProgramName() override { return "test"; }
    void setupProgram(const std::shared_ptr<RenderingContextInterface> &) override {}
    void preRender(const std::shared_ptr<RenderingContextInterface> &, bool) override {}
    void setBlendMode(BlendMode) override {}
    bool usesModelMatrix() override { return false; }
};


class RasterShader final : public RasterShaderInterface {
public:
    bool writesDepth = false;
    float depthToleranceMeters = -1.0f;
    int depthUpdates = 0;
    void setStyle(const RasterShaderStyle &) override {}
    void setDrapedDepth(bool writes, float toleranceMeters) override {
        writesDepth = writes;
        depthToleranceMeters = toleranceMeters;
        ++depthUpdates;
    }
    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override { return std::make_shared<TestProgram>(); }
};

class ColorShader final : public ColorShaderInterface {
public:
    void setColor(float, float, float, float) override {}
    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override { return std::make_shared<TestProgram>(); }
};

class PolygonShader final : public PolygonGroupShaderInterface {
public:
    int uploads = 0;
    void setStyles(const SharedBytes &) override { ++uploads; }
    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override { return std::make_shared<TestProgram>(); }
};

class ShaderFactory final : public ShaderFactoryInterface {
public:
    std::vector<std::shared_ptr<RasterShader>> rasterShaders;
    int displacedRasterRequests = 0;
    std::shared_ptr<PolygonShader> extrusionShader = std::make_shared<PolygonShader>();
    std::shared_ptr<RasterShaderInterface> rasterShader() {
        auto shader = std::make_shared<RasterShader>();
        rasterShaders.push_back(shader);
        return shader;
    }
    std::shared_ptr<AlphaShaderInterface> createAlphaShader() override { return std::make_shared<AlphaShader>(); }
    std::shared_ptr<AlphaShaderInterface> createUnitSphereAlphaShader() override { return {}; }
    std::shared_ptr<AlphaInstancedShaderInterface> createAlphaInstancedShader() override { return {}; }
    std::shared_ptr<AlphaInstancedShaderInterface> createUnitSphereAlphaInstancedShader() override { return {}; }
    std::shared_ptr<LineGroupShaderInterface> createLineGroupShader() override { return {}; }
    std::shared_ptr<LineGroupShaderInterface> createUnitSphereLineGroupShader() override { return {}; }
    std::shared_ptr<LineGroupShaderInterface> createSimpleLineGroupShader() override { return {}; }
    std::shared_ptr<LineGroupShaderInterface> createUnitSphereSimpleLineGroupShader() override { return {}; }
    std::shared_ptr<ColorShaderInterface> createUnitSphereColorShader() override { return {}; }
    std::shared_ptr<ColorShaderInterface> createColorShader() override { return {}; }
    std::shared_ptr<ColorShaderInterface> createPolygonTessellatedShader(bool unitSphere) override { return {}; }
    std::shared_ptr<ColorShaderInterface> createQuadTessellatedDisplacedColorShader() override { return std::make_shared<ColorShader>(); }
    std::shared_ptr<TerrainHeightFieldBlitShaderInterface> createTerrainHeightFieldBlitShader() override { return std::make_shared<BlitShader>(); }
    std::shared_ptr<ColorCircleShaderInterface> createColorCircleShader() override { return {}; }
    std::shared_ptr<ColorCircleShaderInterface> createUnitSphereColorCircleShader() override { return {}; }
    std::shared_ptr<PolygonGroupShaderInterface> createPolygonGroupShader(bool isStriped, bool unitSphere) override { return std::make_shared<PolygonShader>(); }
    std::shared_ptr<PolygonGroupShaderInterface> createPolygonExtrusionGroupShader(bool unitSphere) override { return extrusionShader; }
    std::shared_ptr<PolygonPatternGroupShaderInterface> createPolygonPatternGroupShader(bool fadeInPattern, bool unitSphere) override { return {}; }
    std::shared_ptr<PolygonGroupShaderInterface> createPolygonExtrusionPatternGroupShader(bool unitSphere) override { return {}; }
    std::shared_ptr<TextShaderInterface> createTextShader() override { return {}; }
    std::shared_ptr<TextInstancedShaderInterface> createTextInstancedShader() override { return {}; }
    std::shared_ptr<TextInstancedShaderInterface> createUnitSphereTextInstancedShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createRasterShader() override { return rasterShader(); }
    std::shared_ptr<RasterShaderInterface> createUnitSphereRasterShader() override { return rasterShader(); }
    std::shared_ptr<RasterShaderInterface> createQuadTessellatedShader() override { return rasterShader(); }
    std::shared_ptr<RasterShaderInterface> createQuadTessellatedDisplacedShader() override {
        ++displacedRasterRequests;
        return rasterShader();
    }
    std::shared_ptr<RasterShaderInterface> createRasterSamplingVisualizationShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createUnitSphereRasterSamplingVisualizationShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createQuadTessellatedSamplingVisualizationShader() override { return {}; }
    std::shared_ptr<RasterShaderInterface> createQuadTessellatedDisplacedSamplingVisualizationShader() override { return {}; }
    std::shared_ptr<StretchShaderInterface> createStretchShader() override { return {}; }
    std::shared_ptr<StretchInstancedShaderInterface> createStretchInstancedShader(bool unitSphere) override { return {}; }
    std::shared_ptr<ColorShaderInterface> createIcosahedronColorShader() override { return {}; }
    std::shared_ptr<MeshLitShaderInterface> createMeshLitShader() override { return {}; }
    std::shared_ptr<SphereEffectShaderInterface> createSphereEffectShader() override { return {}; }
    std::shared_ptr<SkySphereShaderInterface> createSkySphereShader() override { return {}; }
    std::shared_ptr<SkySphereShaderInterface> createSkySphereLocalShader() override { return {}; }
    std::shared_ptr<ElevationInterpolationShaderInterface> createElevationInterpolationShader() override { return {}; }
};

class Layer final : public SimpleLayerInterface {
public:
    std::shared_ptr<MapInterface> map;
    std::vector<std::shared_ptr<RenderPassInterface>> passes;
    std::vector<std::shared_ptr<ComputePassInterface>> computes;
    std::vector<std::shared_ptr<ComputePassInterface>> buildComputePasses() override { return computes; }
    void onAdded(const std::shared_ptr<MapInterface> &value, int32_t) override { map = value; }
    std::vector<std::shared_ptr<RenderPassInterface>> buildRenderPasses() override { return passes; }
};

std::shared_ptr<RenderPass> pass(int32_t index) {
    return std::make_shared<RenderPass>(RenderPassConfig(index, false, nullptr, 0, 0, 0, 0),
        std::vector<std::shared_ptr<RenderObjectInterface>>{std::make_shared<RenderObject>(std::make_shared<Quad>())});
}

struct Fixture {
    std::shared_ptr<Context> context = std::make_shared<Context>();
    std::shared_ptr<GraphicsFactory> graphics = std::make_shared<GraphicsFactory>();
    std::shared_ptr<MapInterface> map;
    std::shared_ptr<Layer> child = std::make_shared<Layer>();
    std::shared_ptr<LayerGroupInterface> group = LayerGroupInterface::create({child}, true);
    std::shared_ptr<LayerInterface> layer = group->asLayerInterface();
    explicit Fixture(bool is3d = false) {
        map = MapInterface::create(graphics, std::make_shared<ShaderFactory>(), context,
            MapConfig(CoordinateSystemFactory::getEpsg3857System()), std::make_shared<TestScheduler>(), 160, is3d);
        map->getCamera()->update();
        layer->onAdded(map, 0);
    }
    ~Fixture() { layer->onRemoved(); }
};


class RasterSourceProbe final : public Tiled2dMapRasterSource {
public:
    using Tiled2dMapRasterSource::Tiled2dMapRasterSource;
    int notifications = 0;
    void notifyTilesUpdates() override { ++notifications; Tiled2dMapRasterSource::notifyTilesUpdates(); }
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    VectorSet<Tiled2dMapRasterTileInfo> getCurrentTiles() override { return tiles.copy(); }
    LayerReadyState isReadyToRenderOffscreen() override { return LayerReadyState::READY; }
    bool selectsTerrain() const { return displacedTerrainTileSelectionEnabled; }
};

class RasterRenderingProbe final : public RasterRenderingInterface {
public:
    explicit RasterRenderingProbe(std::shared_ptr<ShaderFactory> factory) : factory(std::move(factory)) {}
    std::shared_ptr<RasterShaderInterface> createShader(const RectCoord &, bool, bool displaced, bool, bool, float) override {
        return displaced ? factory->createQuadTessellatedDisplacedShader() : factory->createQuadTessellatedShader();
    }
    BlendMode getBlendMode() override { return BlendMode::MULTIPLY; }
    void update(const std::shared_ptr<MapInterface> &) override {}
private:
    std::shared_ptr<ShaderFactory> factory;
};

class TestRasterLayer final : public Tiled2dMapRasterLayer {
public:
    using Tiled2dMapRasterLayer::Tiled2dMapRasterLayer;
    std::vector<std::string> callbackNames;
    size_t visibleObjects() const { return tileObjectMap.size(); }
    size_t sourceCount() const { return sourceInterfaces.size(); }
    void notifyImagerySource() { rasterSource.unsafe()->notifyTilesUpdates(); }
    void onTilesUpdated(const std::string &name, VectorSet<Tiled2dMapRasterTileInfo> tiles) override {
        callbackNames.push_back(name);
        Tiled2dMapRasterLayer::onTilesUpdated(name, std::move(tiles));
    }
    void useTestProgram() { shader = std::make_shared<TestProgram>(); }
    std::shared_ptr<RasterSourceProbe> installSourceProbe() {
        auto self = std::static_pointer_cast<Tiled2dMapRasterLayer>(shared_from_this());
        auto source = std::make_shared<RasterSourceProbe>(mapInterface->getMapConfig(), layerConfig,
            mapInterface->getCoordinateConverterHelper(), mapInterface->getScheduler(), tileLoaders,
            WeakActor<Tiled2dMapRasterSourceListener>(mailbox, self), 160, layerConfig->getLayerName());
        rasterSource = Actor<Tiled2dMapRasterSource>(std::make_shared<Mailbox>(mapInterface->getScheduler()),
            std::static_pointer_cast<Tiled2dMapRasterSource>(source));
        setSourceInterfaces({rasterSource.weakActor<Tiled2dMapSourceInterface>()});
        return source;
    }
    std::shared_ptr<Quad> tileGraphic() const {
        return tileObjectMap.empty() ? nullptr : std::dynamic_pointer_cast<Quad>(tileObjectMap.begin()->second->getGraphicsObject());
    }
};

class TestGeometryLayer final : public TerrainGeometryLayer {
public:
    using TerrainGeometryLayer::TerrainGeometryLayer;

    void useTestProgram() { shader = std::make_shared<TestProgram>(); }
    size_t visibleObjects() const { return tileObjectMap.size(); }
    size_t sourceCount() const { return sourceInterfaces.size(); }
    std::shared_ptr<TextureHolderInterface> geometryTexture() const {
        return tileObjectMap.empty() ? nullptr : tileObjectMap.begin()->first.textureHolder;
    }
    size_t geometryMaskCount() const {
        return tileObjectMap.empty() ? 0 : tileObjectMap.begin()->first.masks.size();
    }
    bool hasGeometryAt(const RectCoord &bounds) const {
        return std::any_of(tileObjectMap.begin(), tileObjectMap.end(), [&bounds](const auto &entry) {
            return entry.first.tileInfo.tileInfo.bounds == bounds;
        });
    }
    bool geometryReady() const {
        return std::all_of(tileObjectMap.begin(), tileObjectMap.end(), [](const auto &entry) {
            return entry.second->getGraphicsObject()->isReady();
        });
    }

};
}

TEST_CASE("Globe raster masks keep non-terrain tile edges exclusive", "[raster][terrain-height-field]") {
    struct Manager final : Tiled2dMapVectorSourceRasterTileDataManager {
        using Tiled2dMapVectorSourceRasterTileDataManager::Tiled2dMapVectorSourceRasterTileDataManager;
    };
    struct Listener final : ActorObject, Tiled2dMapRasterSourceListener {
        WeakActor<Tiled2dMapVectorSourceRasterTileDataManager> manager;
        void onTilesUpdated(const std::string &name, VectorSet<Tiled2dMapRasterTileInfo> tiles) override {
            manager.message(MFN(&Tiled2dMapVectorSourceRasterTileDataManager::onRasterTilesUpdated), name, std::move(tiles));
        }
    };
    auto scheduler = std::make_shared<TestScheduler>();
    auto graphics = std::make_shared<GraphicsFactory>();
    graphics->tessellation = true;
    auto map = MapInterface::create(graphics, std::make_shared<ShaderFactory>(), std::make_shared<Context>(),
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 160, true);
    const auto converter = map->getCoordinateConverterHelper();
    const auto description = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("raster", R"({
        "version":8,"sources":{"shade":{"type":"raster","tiles":["fixture://{z}/{x}/{y}.png"]}},
        "layers":[{"id":"shade","type":"raster","source":"shade","paint":{"raster-opacity":0.5}}]
    })", nullptr, {}, std::make_shared<StringInterner>(ValueKeys::newStringInterner()), {}).mapDescription;
    REQUIRE(description);
    auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>("shade", "fixture://{z}/{x}/{y}.png");
    Actor<Listener> listener(std::make_shared<Mailbox>(scheduler));
    Actor<RasterSourceProbe> source(std::make_shared<Mailbox>(scheduler), map->getMapConfig(), config, converter, scheduler,
        std::vector<std::shared_ptr<LoaderInterface>>{}, listener.weakActor<Tiled2dMapRasterSourceListener>(), 160, "shade");
    Actor<Tiled2dMapVectorReadyManager> ready(std::make_shared<Mailbox>(scheduler), source.weakActor<Tiled2dMapSourceReadyInterface>());
    Actor<Manager> manager(std::make_shared<Mailbox>(scheduler),
        WeakActor<Tiled2dMapVectorLayer>(), description, config, description->layers.front(),
        source.weakActor<Tiled2dMapRasterSource>(), ready, nullptr, 1.0);
    manager.unsafe()->onAdded(map);
    listener.unsafe()->manager = manager.weakActor<Tiled2dMapVectorSourceRasterTileDataManager>();
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    std::vector<QuadCoord> expectedFrames;
    for (int x = 0; x < 2; ++x) {
        const RectCoord bounds(Coord(4326, x * 5, 50, 0), Coord(4326, (x + 1) * 5, 45, 0));
        const QuadCoord frame(bounds.topLeft, Coord(4326, bounds.bottomRight.x, 50, 0),
                              bounds.bottomRight, Coord(4326, bounds.topLeft.x, 45, 0));
        expectedFrames.push_back(converter->convertQuadToRenderSystem(frame));
        tiles.insert(Tiled2dMapRasterTileInfo(
            Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, x, 0, 0, 6, 0), 1), nullptr,
            {PolygonCoord({frame.topLeft, frame.topRight, frame.bottomRight, frame.bottomLeft}, {})}, TileState::VISIBLE, 0));
    }

    const auto checkMasks = [&](bool terrain) {
        const size_t previousCount = graphics->tessellatedMasks.size();
        scheduler->drainUntil(0);
        REQUIRE(graphics->tessellatedMasks.size() == previousCount + 2);
        for (size_t i = 0; i < 2; ++i) {
            const auto &vertices = graphics->tessellatedMasks[previousCount + i]->vertexData;
#if defined(__APPLE__)
            constexpr size_t stride = 6;
#else
            constexpr size_t stride = 5;
#endif
            REQUIRE(vertices.size() == 4 * stride);
            const auto &expected = expectedFrames[i];
            const Coord corners[] = {expected.topLeft, expected.topRight, expected.bottomRight, expected.bottomLeft};
            for (size_t corner = 0; corner < 4; ++corner) {
                const double dx = std::abs(vertices[corner * stride + stride - 2] - corners[corner].x);
                const double dy = std::abs(vertices[corner * stride + stride - 1] - corners[corner].y);
                if (terrain) {
                    CHECK(dx > 1e-6);
                    CHECK(dy > 1e-6);
                } else {
                    CHECK(dx < 1e-6);
                    CHECK(dy < 1e-6);
                }
            }
        }
    };
    source.unsafe()->tiles = tiles.copy();
    source.unsafe()->notifyTilesUpdates();
    checkMasks(false);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(converter, 1.0, RasterDemEncoding::TERRARIUM);
    manager.unsafe()->setElevationProvider(provider);
    checkMasks(true);
    CHECK(source.unsafe()->notifications == 2);
    manager.unsafe()->setElevationProvider(provider);
    scheduler->drainUntil(0);
    CHECK(source.unsafe()->notifications == 2);
    manager.unsafe()->setElevationProvider(nullptr);
    checkMasks(false);
    CHECK(source.unsafe()->notifications == 3);
    manager.unsafe()->onRemoved();
}

TEST_CASE("Displaced imagery uses one source and the map's terrain provider", "[map-terrain][terrain-height-field]") {
    Fixture f(true);
    f.graphics->tessellation = true;
    const auto config = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "imagery", "https://example.com/imagery/{z}/{x}/{y}", std::nullopt, 0, 2);
    const auto dem = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "dem", "https://example.com/dem/{z}/{x}/{y}", std::nullopt, 0, 2);
    auto layer = std::make_shared<TestRasterLayer>(config, std::vector<std::shared_ptr<LoaderInterface>>{}, false);
    layer->useTestProgram();
    layer->onAdded(f.map, 1);

    REQUIRE(layer->sourceCount() == 1);
    auto terrain = terrainForMap(f.map);
    REQUIRE(terrain);
    CHECK_FALSE(terrain->elevationProvider());
    CHECK_FALSE(terrain->heightField());
    auto scheduler = std::static_pointer_cast<TestScheduler>(f.map->getScheduler());
    scheduler->drain();
    layer->callbackNames.clear();
    layer->notifyImagerySource();
    scheduler->drain();
    REQUIRE(layer->callbackNames.size() == 1);
    CHECK(layer->callbackNames.front() == "imagery");
    CHECK(config->getLayerName() == "imagery");

    const RectCoord bounds(Coord(3857, -1, 1, 0), Coord(3857, 1, -1, 0));
    const auto tile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    layer->onTilesUpdated(config->getLayerName(), {tile});
    REQUIRE(layer->visibleObjects() == 1);
    layer->setupTiles();
    CHECK_FALSE(layer->buildRenderPasses().empty());

    int sourceOwner = 0;
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                                  1.0, RasterDemEncoding::MAPBOX);
    terrain->setSource(&sourceOwner, MapTerrain::SourceKind::vectorStyle, 0, provider, 3857);
    scheduler->drain();
    CHECK(terrain->elevationProvider() == provider);
    CHECK(layer->sourceCount() == 1);
    layer->onRemoved();
    scheduler->drain();
    CHECK(terrain->elevationProvider() == provider);
    terrain->removeSource(&sourceOwner);
    scheduler->drain();
}

TEST_CASE("Displaced raster stencil masks carry tessellation frame coordinates", "[terrain-height-field]") {
#if defined(__APPLE__)
    constexpr int32_t floatsPerVertex = 6; // float4 position + float2 frame coordinate
#else
    constexpr int32_t floatsPerVertex = 5; // float3 position + float2 frame coordinate
#endif
    Fixture f(true);
    f.graphics->tessellation = true;
    auto config = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "imagery", "https://example.com/imagery/{z}/{x}/{y}", std::nullopt, 0, 2);
    auto zoomInfo = config->getZoomInfo();
    zoomInfo.maskTile = true;
    config = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "imagery", "https://example.com/imagery/{z}/{x}/{y}", zoomInfo, 0, 2);
    auto layer = std::make_shared<TestRasterLayer>(config,
        std::vector<std::shared_ptr<LoaderInterface>>{}, false);
    if (GENERATE(false, true)) layer->useTestProgram();
    layer->setUseMaskTileGeometry(false);
    layer->onAdded(f.map, 1);

    const RectCoord bounds(Coord(3857, -1000, 1000, 0), Coord(3857, 1000, -1000, 0));
    const auto tileId = Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 1);
    const std::vector<PolygonCoord> firstMask{
        PolygonCoord({Coord(3857, -1000, 1000, 0), Coord(3857, 1000, 1000, 0),
                      Coord(3857, 1000, -1000, 0)}, {})};
    layer->onTilesUpdated("imagery", {Tiled2dMapRasterTileInfo(
        tileId, std::make_shared<Texture>(), firstMask, TileState::VISIBLE, 0)});
    REQUIRE(f.graphics->tessellatedMasks.size() == 1);
    CHECK(f.graphics->tessellatedMasks.back()->indexCount == 3);
    CHECK(f.graphics->tessellatedMasks.back()->vertexFloats == 3 * floatsPerVertex);
    CHECK(f.graphics->tessellatedMasks.back()->subdivision == 5);
    layer->setupTiles();

    const std::vector<PolygonCoord> updatedMask{
        PolygonCoord({Coord(3857, -1000, 1000, 0), Coord(3857, 1000, 1000, 0),
                      Coord(3857, 1000, -1000, 0), Coord(3857, -1000, -1000, 0)}, {})};
    layer->onTilesUpdated("imagery", {Tiled2dMapRasterTileInfo(
        tileId, std::make_shared<Texture>(), updatedMask, TileState::VISIBLE, 0)});
    REQUIRE(f.graphics->tessellatedMasks.size() == 2);
    CHECK(f.graphics->tessellatedMasks.back()->indexCount == 6);
    CHECK(f.graphics->tessellatedMasks.back()->vertexFloats == 4 * floatsPerVertex);
    CHECK(f.graphics->tessellatedMasks.back()->subdivision == 5);
    layer->onRemoved();
}

TEST_CASE("Raster and terrain geometry share subdivision bounds and tile adjustment", "[terrain-height-field][raster-subdivision]") {
    const bool geometryOnly = GENERATE(false, true);
    Fixture f(true);
    f.graphics->tessellation = true;
    auto config = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "imagery", "https://example.com/imagery/{z}/{x}/{y}", std::nullopt, 0, 2);
    auto zoomInfo = config->getZoomInfo();
    zoomInfo.maskTile = true;
    config = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "imagery", "https://example.com/imagery/{z}/{x}/{y}", zoomInfo, 0, 2);
    std::shared_ptr<Tiled2dMapRasterLayer> layer;
    if (geometryOnly) {
        auto concrete = std::make_shared<TestGeometryLayer>(config, false);
        concrete->useTestProgram();
        layer = concrete;
    } else {
        auto concrete = std::make_shared<TestRasterLayer>(config,
            std::vector<std::shared_ptr<LoaderInterface>>{}, false);
        concrete->useTestProgram();
        layer = concrete;
    }
    layer->setUseMaskTileGeometry(true);
    layer->onAdded(f.map, 1);
    const RectCoord bounds(Coord(3857, -1000, 1000, 0), Coord(3857, 1000, -1000, 0));
    const auto id = Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 1);
    const std::vector<PolygonCoord> mask{
        PolygonCoord({Coord(3857, -1000, 1000, 0), Coord(3857, 1000, 1000, 0),
                      Coord(3857, 1000, -1000, 0), Coord(3857, -1000, -1000, 0)}, {})};
    const auto texture = std::make_shared<Texture>();
    struct Case { int32_t base; int32_t tile; int32_t expected; };
    const Case cases[] = {{8, 0, 5}, {5, 0, 5}, {6, -2, 4}, {9, -6, 3},
                          {3, 1, 4}, {0, 0, 0}, {-1, 0, 0}, {3, -8, 0},
                          {INT32_MAX, INT32_MAX, 5}, {INT32_MIN, INT32_MIN, 0}};
    for (const auto &test : cases) {
        CAPTURE(geometryOnly, test.base, test.tile);
        layer->set3dSubdivisionFactor(test.base);
        layer->onTilesUpdated("imagery", {Tiled2dMapRasterTileInfo(id, texture, mask, TileState::VISIBLE, test.tile)});
        layer->setupTiles();
        REQUIRE(f.graphics->texturedPolygons.size() == 1);
        CHECK(f.graphics->texturedPolygons.front()->subdivision == test.expected);
    }
    layer->onRemoved();
}

TEST_CASE("Raster tile changes commit with their render passes", "[map-terrain][terrain-height-field]") {
    const bool geometryOnly = GENERATE(false, true);
    Fixture f(true);
    f.graphics->tessellation = true;
    auto config = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "imagery", "https://example.com/imagery/{z}/{x}/{y}", std::nullopt, 0, 2);
    auto zoomInfo = config->getZoomInfo();
    zoomInfo.maskTile = true;
    config = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "imagery", "https://example.com/imagery/{z}/{x}/{y}", zoomInfo, 0, 2);
    std::shared_ptr<Tiled2dMapRasterLayer> layer;
    if (geometryOnly) {
        auto displacedLayer = std::make_shared<TestGeometryLayer>(config, false);
        displacedLayer->useTestProgram();
        layer = displacedLayer;
    } else {
        auto rasterLayer = std::make_shared<TestRasterLayer>(config,
            std::vector<std::shared_ptr<LoaderInterface>>{}, false);
        rasterLayer->useTestProgram();
        layer = rasterLayer;
    }
    layer->setUseMaskTileGeometry(true);
    layer->onAdded(f.map, 1);
    layer->set3dSubdivisionFactor(3);

    const RectCoord parentBounds(Coord(3857, -1000, 1000, 0), Coord(3857, 1000, -1000, 0));
    const RectCoord childBounds(Coord(3857, 0, 1000, 0), Coord(3857, 1000, -1000, 0));
    const auto parentId = Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(parentBounds, 0, 0, 0, 0, 0), 1);
    const auto childId = Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(childBounds, 0, 1, 0, 1, 0), 2);
    const std::vector<PolygonCoord> full{
        PolygonCoord({Coord(3857, -1000, 1000, 0), Coord(3857, 1000, 1000, 0),
                      Coord(3857, 1000, -1000, 0), Coord(3857, -1000, -1000, 0)}, {})};
    const std::vector<PolygonCoord> left{
        PolygonCoord({Coord(3857, -1000, 1000, 0), Coord(3857, 0, 1000, 0),
                      Coord(3857, 0, -1000, 0), Coord(3857, -1000, -1000, 0)}, {})};
    const std::vector<PolygonCoord> right{
        PolygonCoord({Coord(3857, 0, 1000, 0), Coord(3857, 1000, 1000, 0),
                      Coord(3857, 1000, -1000, 0), Coord(3857, 0, -1000, 0)}, {})};
    const auto parent = [&](const std::vector<PolygonCoord> &mask, TileState state, int factor = 0) {
        return Tiled2dMapRasterTileInfo(parentId, std::make_shared<Texture>(), mask, state, factor);
    };
    const auto child = [&] {
        return Tiled2dMapRasterTileInfo(childId, std::make_shared<Texture>(), right, TileState::VISIBLE, 0);
    };

    layer->onTilesUpdated("imagery", {parent(full, TileState::VISIBLE)});
    REQUIRE(f.graphics->texturedPolygons.size() == 1);
    const auto parentPolygon = f.graphics->texturedPolygons.front();
    layer->setupTiles();
    REQUIRE(parentPolygon->geometryUpdates == 1);
    const auto oldPass = layer->buildRenderPasses().front();
    REQUIRE(oldPass->getRenderObjects().size() == 1);

    layer->onTilesUpdated("imagery", {parent(left, TileState::VISIBLE), child()});
    CHECK(parentPolygon->geometryUpdates == 1);
    CHECK(oldPass->getRenderObjects().size() == 1);
    CHECK(layer->buildRenderPasses().front() == oldPass);
    layer->setupTiles();
    CHECK(parentPolygon->geometryUpdates == 2);
    REQUIRE(layer->buildRenderPasses().front()->getRenderObjects().size() == 2);

    // A factor-only notification must reach graphics setup, while leaving the old pass untouched.
    const auto subdivisionBefore = parentPolygon->subdivision;
    layer->onTilesUpdated("imagery", {parent(left, TileState::VISIBLE, 1), child()});
    CHECK(parentPolygon->subdivision == subdivisionBefore);
    layer->setupTiles();
    CHECK(parentPolygon->subdivision != subdivisionBefore);

    // The final state wins even if graphics has not processed an intermediate notification.
    layer->onTilesUpdated("imagery", {parent(left, TileState::CACHED, 1), child()});
    layer->onTilesUpdated("imagery", {parent(left, TileState::VISIBLE, 1), child()});
    layer->setupTiles();
    CHECK(layer->buildRenderPasses().front()->getRenderObjects().size() == 2);

    // Reappearance cancels a queued removal; a later completed removal clears the pass.
    layer->onTilesUpdated("imagery", {parent(full, TileState::VISIBLE, 1)});
    layer->onTilesUpdated("imagery", {parent(left, TileState::VISIBLE, 1), child()});
    layer->setupTiles();
    CHECK(layer->buildRenderPasses().front()->getRenderObjects().size() == 2);
    layer->onTilesUpdated("imagery", {});
    layer->setupTiles();
    CHECK(layer->buildRenderPasses().empty());
    layer->onRemoved();
}

TEST_CASE("Terrain geometry reuses the selected global tiles", "[map-terrain][terrain-height-field]") {
    Fixture f(true);
    f.graphics->tessellation = true;
    const auto dem = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "dem", "https://example.com/dem/{z}/{x}/{y}", std::nullopt, 0, 2);
    auto layer = std::make_shared<TestGeometryLayer>(dem, false);
    layer->useTestProgram();
    layer->onAdded(f.map, 1);
    REQUIRE(layer->mailbox);
    REQUIRE(layer->sourceCount() == 0);
    CHECK(layer->getConfig() == dem);
    auto terrain = terrainForMap(f.map);
    REQUIRE(terrain);
    CHECK_FALSE(terrain->elevationProvider());
    auto scheduler = std::static_pointer_cast<TestScheduler>(f.map->getScheduler());
    scheduler->drain();
    const RectCoord bounds(Coord(3857, -1000, 1000, 0), Coord(3857, 1000, -1000, 0));
    const auto tile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    int sourceOwner = 0;
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                                  1.0, RasterDemEncoding::MAPBOX);
    provider->onTilesUpdated({tile});
    terrain->setSource(&sourceOwner, MapTerrain::SourceKind::vectorStyle, 0, provider, 3857);
    terrain->onTilesUpdated(&sourceOwner, {tile});
    scheduler->drain();
    CHECK(terrain->elevationProvider() == provider);
    REQUIRE(layer->visibleObjects() == 1);
    layer->setupTiles();
    CHECK(layer->geometryReady());
    CHECK_FALSE(layer->buildRenderPasses().empty());
    CHECK(layer->sourceCount() == 0);
    CHECK(terrain->elevationProvider() == provider);
    layer->onRemoved();
    scheduler->drain();
    CHECK(terrain->elevationProvider() == provider);
    terrain->removeSource(&sourceOwner);
    scheduler->drain();
}

TEST_CASE("Terrain geometry requires a config and has no imagery loaders", "[terrain-height-field]") {
    const auto geometry = DefaultTiled2dMapLayerConfigs::webMercator("geometry", "unused://{z}/{x}/{y}");
    CHECK_NOTHROW(std::make_shared<TestGeometryLayer>(geometry, false));
    CHECK_THROWS_AS(std::make_shared<TestGeometryLayer>(nullptr, false), std::invalid_argument);
}

TEST_CASE("Standard raster tiles switch pipelines when global terrain changes", "[map-terrain][terrain-height-field][raster-unification]") {
    const bool renderingMode = GENERATE(false, true);
    Fixture f(true);
    f.graphics->tessellation = true;
    f.context->supportsTerrainTargets = true;
    const auto shaders = std::make_shared<ShaderFactory>();
    f.map = MapInterface::create(f.graphics, shaders, f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto config = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "imagery", "https://example.com/imagery/{z}/{x}/{y}", std::nullopt, 0, 15);
    auto zoomInfo = config->getZoomInfo();
    zoomInfo.maskTile = false;
    config = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "imagery", "https://example.com/imagery/{z}/{x}/{y}", zoomInfo, 0, 15);
    auto layer = std::make_shared<TestRasterLayer>(config,
        std::vector<std::shared_ptr<LoaderInterface>>{}, false);
    if (renderingMode) layer->setRendering(std::make_shared<RasterRenderingProbe>(shaders));
    layer->onAdded(f.map, 1);
    auto scheduler = std::static_pointer_cast<TestScheduler>(f.map->getScheduler());
    scheduler->drain();
    const auto source = layer->installSourceProbe();
    const RectCoord bounds(Coord(3857, 0, 100, 0), Coord(3857, 100, 0, 0));
    const auto tile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    source->tiles = {tile};
    layer->onTilesUpdated("imagery", {tile});
    REQUIRE_FALSE(f.graphics->quads.empty());
    const auto flatQuad = layer->tileGraphic();
    REQUIRE(shaders->rasterShaders.size() == 1);
    CHECK(shaders->displacedRasterRequests == 0);
    CHECK(f.graphics->displacedQuadRequests == 0);
    CHECK_FALSE(source->selectsTerrain());
    layer->setupTiles();
    CHECK_FALSE(flatQuad->terrainDisplaced);
    CHECK(layer->asLayerInterface()->isReadyToRenderOffscreen() == LayerReadyState::READY);

    auto terrain = terrainForMap(f.map);
    int sourceOwner = 0;
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                               1.0, RasterDemEncoding::MAPBOX);
    provider->onTilesUpdated({tile});
    terrain->setSource(&sourceOwner, MapTerrain::SourceKind::vectorStyle, 0, provider, 3857);
    terrain->onTilesUpdated(&sourceOwner, {tile});
    scheduler->drain();
    REQUIRE(terrain->heightField());
    const auto rasterQuad = layer->tileGraphic();
    REQUIRE(rasterQuad);
    CHECK(rasterQuad != flatQuad);
    CHECK(flatQuad->clears == 1);
    CHECK(source->selectsTerrain());
    CHECK(shaders->displacedRasterRequests == 1);
    const auto rasterShader = shaders->rasterShaders.back();
    CHECK(rasterShader->writesDepth == !renderingMode);
    CHECK(rasterShader->depthToleranceMeters == (renderingMode ? -1.0f : 0.0f));
    REQUIRE_FALSE(terrain->buildRenderPasses().empty());
    // A matching DEM tile alone leaves unfilled neighbours at the filtered outer edge.
    CHECK_FALSE(rasterQuad->terrainDisplaced);
    const RectCoord demBounds(Coord(3857, -1000, 1000, 0), Coord(3857, 1000, -1000, 0));
    const auto demTile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(demBounds, 0, 0, 0, 15, 15), 1),
        std::make_shared<Texture>(256), {}, TileState::VISIBLE, 0);
    provider->onTilesUpdated({demTile});
    terrain->onTilesUpdated(&sourceOwner, {demTile});
    scheduler->drain();
    REQUIRE_FALSE(terrain->buildRenderPasses().empty());
    CHECK(rasterQuad->terrainDisplaced);
    // Shared DEM arrival changes displacement, not physical raster self-occlusion.
    // A depth-read-only draw with a large tolerance lets rear tile fragments overwrite nearer terrain.
    CHECK(rasterShader->writesDepth == !renderingMode);
    CHECK(rasterShader->depthToleranceMeters == (renderingMode ? -1.0f : 0.0f));
    terrain->removeSource(&sourceOwner);
    scheduler->drain();
    const auto restoredQuad = layer->tileGraphic();
    REQUIRE(restoredQuad);
    CHECK(restoredQuad != rasterQuad);
    CHECK(rasterQuad->clears == 1);
    CHECK_FALSE(restoredQuad->terrainDisplaced);
    CHECK_FALSE(source->selectsTerrain());
    CHECK(shaders->displacedRasterRequests == 1);
    CHECK(f.graphics->tessellatedQuadRequests == 2);
    CHECK(restoredQuad->loadedTexture == tile.textureHolder);
    CHECK(layer->asLayerInterface()->isReadyToRenderOffscreen() == LayerReadyState::READY);

    // Replacing and removing terrain before a render must not revive cleared tile objects.
    terrain->setSource(&sourceOwner, MapTerrain::SourceKind::vectorStyle, 0, provider, 3857);
    scheduler->drain();
    const auto replacementQuad = layer->tileGraphic();
    REQUIRE(replacementQuad);
    CHECK(replacementQuad != restoredQuad);
    CHECK(restoredQuad->clears == 1);
    terrain->removeSource(&sourceOwner);
    scheduler->drain();
    CHECK(replacementQuad->clears == 1);
    CHECK_FALSE(source->selectsTerrain());
    REQUIRE(layer->tileGraphic());
    CHECK(layer->tileGraphic()->loadedTexture == tile.textureHolder);
    layer->onRemoved();
}

TEST_CASE("DEM-only geometry follows terrain replacement removal and reattachment", "[map-terrain][terrain-height-field]") {
    Fixture f(true);
    f.graphics->tessellation = true;
    const auto dem = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "dem", "https://example.com/dem/{z}/{x}/{y}", std::nullopt, 0, 2);
    auto layer = std::make_shared<TestGeometryLayer>(dem, false);
    layer->useTestProgram();
    auto scheduler = std::static_pointer_cast<TestScheduler>(f.map->getScheduler());
    auto terrain = terrainForMap(f.map);
    REQUIRE(terrain);
    const RectCoord firstBounds(Coord(3857, -1000, 1000, 0), Coord(3857, 0, -1000, 0));
    const RectCoord secondBounds(Coord(3857, 0, 1000, 0), Coord(3857, 1000, -1000, 0));
    const auto firstTile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(firstBounds, 0, 0, 0, 0, 0), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    const auto secondTile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(secondBounds, 1, 0, 0, 0, 0), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    int firstOwner = 0;
    int secondOwner = 0;
    auto firstProvider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                                       1.0, RasterDemEncoding::MAPBOX);
    auto secondProvider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                                        1.0, RasterDemEncoding::MAPBOX);
    firstProvider->onTilesUpdated({firstTile});
    terrain->setSource(&firstOwner, MapTerrain::SourceKind::vectorStyle, 0, firstProvider, 3857);
    terrain->onTilesUpdated(&firstOwner, {firstTile});
    scheduler->drain();
    layer->onAdded(f.map, 1);
    scheduler->drain();
    REQUIRE(terrain->heightField());
    CHECK(layer->hasGeometryAt(firstBounds));
    layer->setupTiles();

    secondProvider->onTilesUpdated({secondTile});
    terrain->setSource(&secondOwner, MapTerrain::SourceKind::vectorStyle, 1, secondProvider, 3857);
    terrain->onTilesUpdated(&secondOwner, {secondTile});
    scheduler->drain();
    CHECK(terrain->elevationProvider() == secondProvider);
    layer->setupTiles();
    CHECK(layer->hasGeometryAt(secondBounds));
    CHECK_FALSE(layer->hasGeometryAt(firstBounds));

    terrain->removeSource(&secondOwner);
    scheduler->drain();
    layer->setupTiles();
    CHECK(terrain->elevationProvider() == firstProvider);
    CHECK(layer->hasGeometryAt(firstBounds));
    CHECK_FALSE(layer->hasGeometryAt(secondBounds));

    terrain->removeSource(&firstOwner);
    scheduler->drain();
    layer->setupTiles();
    CHECK_FALSE(terrain->elevationProvider());
    CHECK(layer->visibleObjects() == 0);

    terrain->setSource(&firstOwner, MapTerrain::SourceKind::vectorStyle, 0, firstProvider, 3857);
    terrain->onTilesUpdated(&firstOwner, {firstTile});
    scheduler->drain();
    layer->setupTiles();
    CHECK(terrain->elevationProvider() == firstProvider);
    CHECK(layer->hasGeometryAt(firstBounds));

    layer->onRemoved();
    scheduler->drain();
    CHECK(terrain->elevationProvider() == firstProvider);
    CHECK(terrain->heightField());
    layer->onAdded(f.map, 1);
    scheduler->drain();
    CHECK(layer->sourceCount() == 0);
    CHECK(layer->hasGeometryAt(firstBounds));
    layer->onRemoved();
    terrain->removeSource(&firstOwner);
    scheduler->drain();
}

TEST_CASE("DEM-only replacement refreshes reused tile IDs and masks", "[map-terrain][terrain-height-field]") {
    Fixture f(true);
    f.graphics->tessellation = true;
    auto dem = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "dem", "https://example.com/dem/{z}/{x}/{y}", std::nullopt, 0, 2);
    auto zoomInfo = dem->getZoomInfo();
    zoomInfo.maskTile = false;
    dem = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "dem", "https://example.com/dem/{z}/{x}/{y}", zoomInfo, 0, 2);
    auto layer = std::make_shared<TestGeometryLayer>(dem, false);
    layer->useTestProgram();
    layer->setUseMaskTileGeometry(false);
    layer->onAdded(f.map, 1);
    auto terrain = terrainForMap(f.map);
    REQUIRE(terrain);
    auto scheduler = std::static_pointer_cast<TestScheduler>(f.map->getScheduler());

    const RectCoord bounds(Coord(3857, -1000, 1000, 0), Coord(3857, 1000, -1000, 0));
    const auto tileId = Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 1);
    const auto firstTexture = std::make_shared<Texture>();
    const auto replacementTexture = std::make_shared<Texture>();
    const auto firstTile = Tiled2dMapRasterTileInfo(tileId, firstTexture, {}, TileState::VISIBLE, 0);
    const std::vector<PolygonCoord> replacementMasks{
        PolygonCoord({Coord(3857, -1000, 1000, 0), Coord(3857, 1000, 1000, 0),
                      Coord(3857, 1000, -1000, 0)}, {})};
    const auto replacementTile = Tiled2dMapRasterTileInfo(
        tileId, replacementTexture, replacementMasks, TileState::VISIBLE, 0);
    REQUIRE(firstTile == replacementTile);

    int firstOwner = 0;
    int replacementOwner = 0;
    auto firstProvider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                                       1.0, RasterDemEncoding::MAPBOX);
    auto replacementProvider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                                             1.0, RasterDemEncoding::MAPBOX);
    firstProvider->onTilesUpdated({firstTile});
    terrain->setSource(&firstOwner, MapTerrain::SourceKind::vectorStyle, 0, firstProvider, 3857);
    terrain->onTilesUpdated(&firstOwner, {firstTile});
    scheduler->drain();
    layer->setupTiles();
    REQUIRE(layer->visibleObjects() == 1);
    CHECK(layer->geometryTexture() == firstTexture);
    CHECK(layer->geometryMaskCount() == 0);

    replacementProvider->onTilesUpdated({replacementTile});
    terrain->setSource(&replacementOwner, MapTerrain::SourceKind::vectorStyle, 1, replacementProvider, 3857);
    terrain->onTilesUpdated(&replacementOwner, {replacementTile});
    scheduler->drain();
    layer->setupTiles();
    REQUIRE(layer->visibleObjects() == 1);
    CHECK(layer->geometryTexture() == replacementTexture);
    CHECK(layer->geometryMaskCount() == replacementMasks.size());
    REQUIRE_FALSE(f.graphics->quads.empty());
    CHECK(f.graphics->quads.back()->loadedTexture == replacementTexture);
    CHECK(layer->sourceCount() == 0);

    layer->onRemoved();
    terrain->removeSource(&replacementOwner);
    terrain->removeSource(&firstOwner);
    scheduler->drain();
}

TEST_CASE("Terrain draping respects fixed mesh density instead of assuming patch grids", "[map-terrain][terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                               1.0, RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, 3857, 256);
    const RectCoord fine(Coord(3857, 0, 1000, 0), Coord(3857, 1000, 0, 0));
    const auto dem = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(fine, 0, 0, 0, 15, 15), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    const RectCoord parentBounds(Coord(3857, -50000, 150000, 0), Coord(3857, 150000, -50000, 0));
    const auto parent = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(parentBounds, 0, 0, 0, 5, 5), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    field->onTilesUpdated({parent, dem});
    REQUIRE_FALSE(field->buildRenderPasses().empty());
    const RectCoord coarse(Coord(3857, 0, 50000, 0), Coord(3857, 50000, 0, 0));
    CHECK(field->isDraped(coarse));
    CHECK_FALSE(field->isDraped(coarse, 32));
    CHECK_FALSE(field->isDraped(coarse, 16));
    CHECK(field->isDraped(fine, 32));
}

TEST_CASE("Coarse fixed meshes refine until their chords follow the finest DEM level", "[map-terrain][terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                               1.0, RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, 3857, 256);
    const RectCoord fine(Coord(3857, 0, 1000, 0), Coord(3857, 1000, 0, 0));
    const auto dem = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(fine, 0, 0, 0, 15, 15), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    const RectCoord parentBounds(Coord(3857, -50000, 150000, 0), Coord(3857, 150000, -50000, 0));
    const auto parent = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(parentBounds, 0, 0, 0, 5, 5), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    field->onTilesUpdated({parent, dem});
    REQUIRE_FALSE(field->buildRenderPasses().empty());

    // A tile the base mesh already drapes keeps it.
    CHECK(field->fixedMeshSegmentsFor(fine, 32, 512) == 32);

    // A tile of a source capped far below the DEM refines by powers of two until it drapes.
    const RectCoord coarse(Coord(3857, 0, 50000, 0), Coord(3857, 50000, 0, 0));
    REQUIRE_FALSE(field->isDraped(coarse, 32));
    const int32_t refined = field->fixedMeshSegmentsFor(coarse, 32, 512);
    CHECK(refined > 32);
    CHECK(refined <= 512);
    CHECK((refined & (refined - 1)) == 0);
    CHECK(field->isDraped(coarse, refined));

    // The cap wins over the chord target.
    CHECK(field->fixedMeshSegmentsFor(coarse, 32, 64) == 64);

    // A tile the DEM does not cover stays on the sphere and keeps the base mesh.
    const RectCoord uncovered(Coord(3857, 1000000, 1050000, 0), Coord(3857, 1050000, 1000000, 0));
    REQUIRE_FALSE(field->hasCoverage(uncovered));
    CHECK(field->fixedMeshSegmentsFor(uncovered, 32, 512) == 32);
}

TEST_CASE("Raster surfaces drape where the DEM covers them and wait for loading DEM tiles", "[map-terrain][terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                               1.0, RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, 3857, 256);
    const auto demTile = [](const RectCoord &bounds, int zoom) {
        return Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, zoom, zoom), 1),
                                        std::make_shared<Texture>(512), {}, TileState::VISIBLE, 0);
    };
    const RectCoord uncovered(Coord(3857, 1000000, 1050000, 0), Coord(3857, 1050000, 1000000, 0));

    // Before the first DEM update the decision is pending; a loading DEM tile keeps it pending.
    field->setLoadingTiles({uncovered});
    CHECK_FALSE(field->rasterDisplacementFor(uncovered).has_value());

    const auto parent = demTile(RectCoord(Coord(3857, -50000, 150000, 0), Coord(3857, 150000, -50000, 0)), 5);
    const auto fine = demTile(RectCoord(Coord(3857, 0, 1000, 0), Coord(3857, 1000, 0, 0)), 15);
    field->onTilesUpdated({parent, fine});
    REQUIRE_FALSE(field->buildRenderPasses().empty());

    // A covered tile drapes even when its mesh is far coarser than the finest DEM.
    const RectCoord coarse(Coord(3857, 0, 50000, 0), Coord(3857, 50000, 0, 0));
    REQUIRE_FALSE(field->isDraped(coarse, 8));
    CHECK(field->rasterDisplacementFor(coarse) == std::optional<bool>(true));

    // An uncovered tile waits while its DEM loads and stays flat once nothing is loading there.
    CHECK_FALSE(field->rasterDisplacementFor(uncovered).has_value());
    field->setLoadingTiles({RectCoord(Coord(3857, 2000000, 2050000, 0), Coord(3857, 2050000, 2000000, 0))});
    CHECK(field->rasterDisplacementFor(uncovered) == std::optional<bool>(false));
    field->setLoadingTiles({});
    CHECK(field->rasterDisplacementFor(uncovered) == std::optional<bool>(false));
}

TEST_CASE("Raster tiles stay drawn while their mesh catches up with a finer DEM", "[map-terrain][terrain-height-field]") {
    struct Manager final : Tiled2dMapVectorSourceRasterTileDataManager {
        using Tiled2dMapVectorSourceRasterTileDataManager::Tiled2dMapVectorSourceRasterTileDataManager;
        using Tiled2dMapVectorSourceTileDataManager::TileRenderObjectGroup;
        using Tiled2dMapVectorSourceTileDataManager::drawsDisplaced;
    };
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                               1.0, RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, 3857, 256);
    const auto demTile = [](const RectCoord &bounds, int zoom) {
        return Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, zoom, zoom), 1),
                                        std::make_shared<Texture>(512), {}, TileState::VISIBLE, 0);
    };
    const auto parent = demTile(RectCoord(Coord(3857, -50000, 150000, 0), Coord(3857, 150000, -50000, 0)), 5);
    const auto fine = demTile(RectCoord(Coord(3857, 0, 1000, 0), Coord(3857, 1000, 0, 0)), 15);

    auto scheduler = std::make_shared<TestScheduler>();
    const auto description = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("raster", R"({
        "version":8,"sources":{"imagery":{"type":"raster","tiles":["fixture://{z}/{x}/{y}.png"]}},
        "layers":[{"id":"imagery","type":"raster","source":"imagery"}]
    })", nullptr, {}, std::make_shared<StringInterner>(ValueKeys::newStringInterner()), {}).mapDescription;
    REQUIRE(description);
    auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>("imagery", "fixture://{z}/{x}/{y}.png");
    Actor<Tiled2dMapVectorReadyManager> ready(std::make_shared<Mailbox>(scheduler), WeakActor<Tiled2dMapSourceReadyInterface>());
    Actor<Manager> manager(std::make_shared<Mailbox>(scheduler), WeakActor<Tiled2dMapVectorLayer>(), description, config,
        description->layers.front(), WeakActor<Tiled2dMapRasterSource>(), ready, nullptr, 1.0);
    manager.unsafe()->setTerrainHeightField(field);

    // A raster tile far coarser than the DEM, drawn with the mesh it last reported.
    const RectCoord coarse(Coord(3857, 0, 50000, 0), Coord(3857, 50000, 0, 0));
    field->onTilesUpdated({parent});
    REQUIRE_FALSE(field->buildRenderPasses().empty());
    const int32_t segments = field->fixedMeshSegmentsFor(coarse, 1, 512);
    REQUIRE(field->isDraped(coarse, segments));
    Manager::TileRenderObjectGroup raster{0, 0, {}, segments, false, true};
    Manager::TileRenderObjectGroup vector{0, 0, {}, segments, false, std::nullopt};
    CHECK(manager.unsafe()->drawsDisplaced(coarse, raster));
    CHECK(manager.unsafe()->drawsDisplaced(coarse, vector));

    // A finer DEM arrives. The field no longer accepts the old mesh, but the raster tile has not refined it
    // yet: it stays drawn instead of opening a hole. Vector geometry keeps the chord guard.
    field->onTilesUpdated({parent, fine});
    REQUIRE_FALSE(field->buildRenderPasses().empty());
    REQUIRE_FALSE(field->isDraped(coarse, segments));
    CHECK(manager.unsafe()->drawsDisplaced(coarse, raster));
    CHECK_FALSE(manager.unsafe()->drawsDisplaced(coarse, vector));

    // The tile's own decision still hides it, and so does missing DEM coverage.
    raster.terrainDisplaced = false;
    CHECK_FALSE(manager.unsafe()->drawsDisplaced(coarse, raster));
    raster.terrainDisplaced = true;
    const RectCoord uncovered(Coord(3857, 1000000, 1050000, 0), Coord(3857, 1050000, 1000000, 0));
    CHECK_FALSE(manager.unsafe()->drawsDisplaced(uncovered, raster));
}

TEST_CASE("Unsupported terrain targets resolve pending displacement and notify existing tiles", "[terrain-height-field]") {
    Fixture f(true);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, 3857, 256);
    const RectCoord bounds(Coord(3857, -20037508.0, 20037508.0, 0), Coord(3857, 0.0, 0.0, 0));
    CHECK_FALSE(field->terrainDisplacementFor(bounds).has_value());

    int notifications = 0;
    std::optional<bool> refreshedDisplacement;
    field->setReferenceChangedCallback([&] {
        ++notifications;
        // The vector layer uses this callback to refresh actors created before target setup.
        refreshedDisplacement = field->terrainDisplacementFor(bounds);
    });
    Tiled2dMapVersionedTileInfo tile(Tiled2dMapTileInfo(bounds, 0, 0, 0, 1, 1), 1);
    field->onTilesUpdated({Tiled2dMapRasterTileInfo(tile, std::make_shared<Texture>(), {}, TileState::VISIBLE, 0)});
    CHECK_FALSE(field->terrainDisplacementFor(bounds).has_value());
    CHECK_FALSE(field->isUpToDate());

    CHECK(field->buildRenderPasses().empty());
    CHECK(f.context->terrainTargetRequests == 1);
    CHECK(f.context->terrainFieldClears == 1);
    CHECK_FALSE(field->isSupported());
    CHECK_FALSE(field->hasContent());
    REQUIRE(field->terrainDisplacementFor(bounds).has_value());
    CHECK_FALSE(*field->terrainDisplacementFor(bounds));
    REQUIRE(refreshedDisplacement.has_value());
    CHECK_FALSE(*refreshedDisplacement);
    CHECK(notifications == 1);
    CHECK(field->isUpToDate());

    CHECK(field->buildRenderPasses().empty());
    CHECK(f.context->terrainTargetRequests == 1);
    CHECK(notifications == 1);
}

TEST_CASE("Retained terrain targets redraw only when DEM tiles change", "[terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, 3857, 256);
    const RectCoord bounds(Coord(3857, -1000000.0, 1000000.0, 0), Coord(3857, 0.0, 0.0, 0));
    const auto tile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 1, 1), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);

    field->onTilesUpdated({tile});
    REQUIRE_FALSE(field->buildRenderPasses().empty());
    REQUIRE_FALSE(f.context->targets.empty());
    for (const auto &[name, target] : f.context->targets) {
        REQUIRE(target->invalidations > 0);
        target->didRender();
    }

    field->buildRenderPasses();
    for (const auto &[name, target] : f.context->targets) {
        CHECK_FALSE(target->needsRender());
    }

    const auto oldQuads = f.graphics->quads;
    const auto replacement = Tiled2dMapRasterTileInfo(tile.tileInfo, std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    field->onTilesUpdated({replacement});
    field->buildRenderPasses();
    for (const auto &quad : oldQuads) CHECK(quad->clears == 1);
    REQUIRE_FALSE(f.context->targets.empty());
    for (const auto &[name, target] : f.context->targets) {
        CHECK(target->needsRender());
        target->didRender();
    }
    field->onTilesUpdated({replacement});
    field->buildRenderPasses();
    for (const auto &[name, target] : f.context->targets) {
        CHECK_FALSE(target->needsRender());
    }

    field->onTilesUpdated({});
    field->buildRenderPasses();
    CHECK(f.context->terrainFieldClears > 0);
}

TEST_CASE("Terrain height field blits both sides of the longitude seam into its finest window", "[terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, 3857, 256);
    constexpr double mercatorEdge = 20037508.34;
    constexpr double tileWidth = 2.0 * mercatorEdge / 4096.0;
    const RectCoord westBounds(Coord(3857, -mercatorEdge, tileWidth, 0),
                               Coord(3857, -mercatorEdge + tileWidth, 0, 0));
    const RectCoord eastBounds(Coord(3857, mercatorEdge - tileWidth, tileWidth, 0),
                               Coord(3857, mercatorEdge, 0, 0));
    const auto texture = std::make_shared<Texture>();
    const auto westTile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(westBounds, 0, 2048, 0, 12, 12), 1),
        texture, {}, TileState::VISIBLE, 0);
    const auto eastTile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(eastBounds, 4095, 2048, 0, 12, 12), 1),
        texture, {}, TileState::VISIBLE, 0);

    field->onTilesUpdated({westTile, eastTile});
    const auto passes = field->buildRenderPasses();
    REQUIRE_FALSE(passes.empty());
    // Both adjacent tiles must contribute to level zero. A linear longitude union puts this
    // window on the opposite side of the globe and leaves its first pass empty.
    CHECK(passes.front()->getRenderObjects().size() == 2);
    const RectCoord parentBounds(Coord(3857, -mercatorEdge, mercatorEdge, 0),
                                 Coord(3857, mercatorEdge, -mercatorEdge, 0));
    const auto parent = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(parentBounds, 0, 0, 0, 0, 0), 1),
        texture, {}, TileState::VISIBLE, 0);
    field->onTilesUpdated({parent, westTile, eastTile});
    field->buildRenderPasses();
    CHECK(field->isDraped(westBounds, 32));
    CHECK(field->isDraped(eastBounds, 32));
    // This small consumer crosses the seam and uses a different CRS from the source DEM.
    const RectCoord seamConsumer(Coord(4326, 179.99, 0.03, 0), Coord(4326, -179.99, 0.02, 0));
    CHECK(field->isDraped(seamConsumer, 32));
}

TEST_CASE("Terrain field requires complete DEM coverage and refreshes when parent coverage changes", "[terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, CoordinateSystemIdentifiers::UnitSphere(), 256);
    const auto tile = [](double west, double east, int32_t zoom, int32_t x) {
        const RectCoord bounds(Coord(CoordinateSystemIdentifiers::UnitSphere(), west, -0.99, 0),
                               Coord(CoordinateSystemIdentifiers::UnitSphere(), east, -1.02, 0));
        return Tiled2dMapRasterTileInfo(
            Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, x, 0, 0, zoom, zoom), 1),
            std::make_shared<Texture>(), {}, TileState::VISIBLE, 0);
    };
    const auto left = tile(-3.01, -3.001, 15, 0);
    const auto right = tile(-2.999, -2.99, 15, 2);
    const auto parent = tile(-3.02, -2.98, 5, 0);
    const RectCoord consumer(Coord(CoordinateSystemIdentifiers::UnitSphere(), -3.002, -0.999, 0),
                             Coord(CoordinateSystemIdentifiers::UnitSphere(), -2.998, -1.001, 0));
    int notifications = 0;
    bool refreshed = false;
    field->setReferenceChangedCallback([&] {
        ++notifications;
        refreshed = field->isDraped(consumer, 512);
    });
    field->onTilesUpdated({left, right});
    REQUIRE_FALSE(field->buildRenderPasses().empty());
    CHECK_FALSE(field->isDraped(consumer, 512));
    CHECK_FALSE(field->hasCoverage(consumer));
    CHECK_FALSE(refreshed);
    // Both corners are within the loaded bounding box, but the central DEM tile is absent.
    field->onTilesUpdated({parent, left, right});
    field->buildRenderPasses();
    CHECK(field->isDraped(consumer, 512));
    CHECK(field->hasCoverage(consumer));
    // Raster coverage survives coarse consumer geometry; vectors retain the chord guard.
    CHECK_FALSE(field->isDraped(consumer, 1));
    CHECK(refreshed);
    CHECK(notifications == 2);
    field->onTilesUpdated({left, right});
    field->buildRenderPasses();
    CHECK_FALSE(field->isDraped(consumer, 512));
    CHECK_FALSE(refreshed);
    CHECK(notifications == 3);
    CHECK_FALSE(field->hasCoverage(consumer));
}

TEST_CASE("Terrain coverage combines adjacent DEM tiles and guards filtered outer edges", "[terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, CoordinateSystemIdentifiers::UnitSphere(), 256);
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    for (int x = 0; x < 2; ++x) {
        const RectCoord bounds(Coord(CoordinateSystemIdentifiers::UnitSphere(), -3.01 + x * 0.01, -0.98, 0),
                               Coord(CoordinateSystemIdentifiers::UnitSphere(), -3.0 + x * 0.01, -1.02, 0));
        tiles.insert(Tiled2dMapRasterTileInfo(
            Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, x, 0, 0, 15, 15), 1),
            std::make_shared<Texture>(), {}, TileState::VISIBLE, 0));
    }
    field->onTilesUpdated(tiles);
    REQUIRE_FALSE(field->buildRenderPasses().empty());
    const RectCoord acrossJoin(Coord(CoordinateSystemIdentifiers::UnitSphere(), -3.001, -0.999, 0),
                               Coord(CoordinateSystemIdentifiers::UnitSphere(), -2.999, -1.001, 0));
    CHECK(field->isDraped(acrossJoin, 512));
    CHECK(field->hasCoverage(acrossJoin));
    // The same consumer in WGS84 must make the same decision; DEM pairing is spatial.
    const RectCoord wgs84(Coord(4326, -3.001 * 180.0 / M_PI + 180.0, -0.999 * 180.0 / M_PI + 90.0, 0),
                          Coord(4326, -2.999 * 180.0 / M_PI + 180.0, -1.001 * 180.0 / M_PI + 90.0, 0));
    CHECK(field->isDraped(wgs84, 512));
    const RectCoord outerEdge(Coord(CoordinateSystemIdentifiers::UnitSphere(), -3.01, -0.999, 0),
                              Coord(CoordinateSystemIdentifiers::UnitSphere(), -3.009, -1.001, 0));
    CHECK_FALSE(field->isDraped(outerEdge, 512));
    CHECK_FALSE(field->hasCoverage(outerEdge));
}

TEST_CASE("Height windows retain selected DEM detail across the full tile footprint", "[terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, CoordinateSystemIdentifiers::UnitSphere(), 1024);
    const double latitudeScale = -std::sin(-0.8);
    const auto tile = [latitudeScale](double west, double north, double width, int32_t zoom, int32_t x, int32_t y) {
        const RectCoord bounds(Coord(CoordinateSystemIdentifiers::UnitSphere(), west, north, 0),
                               Coord(CoordinateSystemIdentifiers::UnitSphere(), west + width, north - width * latitudeScale, 0));
        return Tiled2dMapRasterTileInfo(
            Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, x, y, 0, zoom, zoom), 1),
            std::make_shared<Texture>(512), {}, TileState::VISIBLE, 0);
    };
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            tiles.insert(tile(-3.002 + x * 0.001, -0.8 + (2 - y) * 0.001 * latitudeScale, 0.001, 15, x, y));
        }
    }
    tiles.insert(tile(-2.996, -0.8, 0.004, 13, 4, 0));
    field->onTilesUpdated(tiles);
    REQUIRE_FALSE(field->buildRenderPasses().empty());
    REQUIRE(f.context->terrainWindows.size() >= 3);
    REQUIRE(f.context->terrainTargetSizes.size() == f.context->terrainWindows.size());
    const auto checkInterior = [](const RectD &window, double x, double y) {
        const double u = (x - window.x) / window.width;
        const double v = (y - window.y) / window.height;
        CHECK(u >= 0.15);
        CHECK(u <= 0.85);
        CHECK(v >= 0.15);
        CHECK(v <= 0.85);
    };
    checkInterior(f.context->terrainWindows[0], -3.002, -0.8 + 0.002 * latitudeScale);
    checkInterior(f.context->terrainWindows[0], -2.998, -0.8 - 0.002 * latitudeScale);
    checkInterior(f.context->terrainWindows[2], -2.996, -0.8);
    checkInterior(f.context->terrainWindows[2], -2.992, -0.8 - 0.004 * latitudeScale);
    CHECK(f.context->terrainWindows[0].width / f.context->terrainTargetSizes[0].x <= 2.0 * 0.001 / 512);
    CHECK(f.context->terrainWindows[2].width / f.context->terrainTargetSizes[2].x <= 2.0 * 0.004 / 512);
    for (const auto &size : f.context->terrainTargetSizes) {
        CHECK(size.x <= 2048);
        CHECK(size.y <= 2048);
    }
}

TEST_CASE("An uncovered coarse filter footprint does not disable valid finer terrain", "[terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                               RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, CoordinateSystemIdentifiers::UnitSphere(), 256);
    const auto tile = [](double west, double width, int zoom) {
        const RectCoord bounds(Coord(CoordinateSystemIdentifiers::UnitSphere(), west, -0.99, 0),
                               Coord(CoordinateSystemIdentifiers::UnitSphere(), west + width, -1.02, 0));
        return Tiled2dMapRasterTileInfo(
            Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, zoom, 0, 0, zoom, zoom), 1),
            std::make_shared<Texture>(512), {}, TileState::VISIBLE, 0);
    };
    const auto fine = tile(-3.01, 0.01, 15);
    // A distant coarse tile expands the outer levels without filling the gap.
    const auto distant = tile(-2.8, 0.1, 5);
    field->onTilesUpdated({fine, distant});
    REQUIRE_FALSE(field->buildRenderPasses().empty());
    REQUIRE(f.context->terrainWindows.size() > 1);
    const double finePad = f.context->terrainWindows.front().width / (2.0 * f.context->terrainTargetSizes.front().x);
    const double coarsePad = f.context->terrainWindows.back().width / (2.0 * f.context->terrainTargetSizes.back().x);
    REQUIRE(coarsePad > finePad * 2);
    const double inset = (finePad + coarsePad) * 0.5;
    const RectCoord consumer(Coord(CoordinateSystemIdentifiers::UnitSphere(), -3.01 + inset, -1.0, 0),
                             Coord(CoordinateSystemIdentifiers::UnitSphere(), -3.005, -1.001, 0));
    CHECK(field->hasCoverage(consumer));
    CHECK(field->isDraped(consumer, 512));
    // Actual missing data still disables draping; do not turn clear texels into terrain.
    field->onTilesUpdated({distant});
    field->buildRenderPasses();
    CHECK_FALSE(field->hasCoverage(consumer));
    field->onTilesUpdated({fine, distant});
    field->buildRenderPasses();
    CHECK(field->hasCoverage(consumer));
}

TEST_CASE("An explicitly built empty DEM selection resolves displacement without skipping initial wait", "[terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, 3857, 256);
    const RectCoord bounds(Coord(3857, 0, 1000, 0), Coord(3857, 1000, 0, 0));
    CHECK_FALSE(field->terrainDisplacementFor(bounds).has_value());
    field->buildRenderPasses();
    CHECK_FALSE(field->terrainDisplacementFor(bounds).has_value());
    std::optional<bool> refreshed;
    field->setReferenceChangedCallback([&] { refreshed = field->terrainDisplacementFor(bounds); });
    field->onTilesUpdated({});
    CHECK_FALSE(field->isUpToDate());
    CHECK_FALSE(field->terrainDisplacementFor(bounds).has_value());
    CHECK(field->buildRenderPasses().empty());
    REQUIRE(field->terrainDisplacementFor(bounds).has_value());
    CHECK_FALSE(*field->terrainDisplacementFor(bounds));
    REQUIRE(refreshed.has_value());
    CHECK_FALSE(*refreshed);
    CHECK(field->isUpToDate());
    field->clear();
    CHECK_FALSE(field->terrainDisplacementFor(bounds).has_value());
}

TEST_CASE("Vector coverage survives tile clips and clears only when stencil bits are reused", "[renderer]") {
    struct CoverageProbe final : Quad {
        std::vector<RenderPassConfig> draws;

        void render(const std::shared_ptr<RenderingContextInterface> &, const RenderPassConfig &config,
                    int64_t, int64_t, const Vec3D &, bool isMasked, double, bool) override {
            CHECK(isMasked);
            draws.push_back(config);
        }
    };

    struct ClipProbe final : Quad {
        int draws = 0;

        void renderAsMask(const std::shared_ptr<RenderingContextInterface> &, const RenderPassConfig &config,
                          int64_t, int64_t, const Vec3D &, double, bool) override {
            CHECK(config.stencilWriteMask == StencilBits::geometryMask);
            ++draws;
        }
    };

    Fixture f;
    Renderer renderer;
    const auto graphic = std::make_shared<CoverageProbe>();
    const auto visible = std::make_shared<RenderObject>(graphic);
    const auto hidden = std::make_shared<RenderObject>(graphic);
    hidden->setHidden(true);

    const auto layer = std::make_shared<RenderPassCoverage>();
    auto enqueue = [&](const auto &coverage, const auto &object, const std::shared_ptr<MaskingObjectInterface> &clip) {
        auto renderPass = std::make_shared<RenderPass>(
            RenderPassConfig(0, false, nullptr, 0, 0, 0, 0),
            std::vector<std::shared_ptr<RenderObjectInterface>>{object}, clip);
        RenderPassStencilOptions options;
        options.coverage = coverage;
        renderPass->setStencilOptions(options);
        renderer.addToRenderQueue(renderPass);
    };

    const auto firstClip = std::make_shared<ClipProbe>();
    const auto secondClip = std::make_shared<ClipProbe>();
    enqueue(layer, hidden, secondClip);
    enqueue(layer, visible, firstClip);
    enqueue(layer, visible, firstClip);
    // The clip survives a style change, while the new style gets its own coverage bit.
    enqueue(std::make_shared<RenderPassCoverage>(), visible, firstClip);
    enqueue(std::make_shared<RenderPassCoverage>(), visible, secondClip);
    for (int i = 0; i < 5; ++i) {
        enqueue(std::make_shared<RenderPassCoverage>(), visible, nullptr);
    }
    renderer.drawFrame(f.context, f.map->getCamera()->asCameraInterface(), nullptr);

    CHECK(firstClip->draws == 1);
    CHECK(secondClip->draws == 1);
    CHECK(f.context->stencilClears == std::vector<int32_t>{
        StencilBits::layerCoverage,
        StencilBits::geometryMask, StencilBits::geometryMask, StencilBits::geometryMask,
        StencilBits::layerCoverage,
    });
    const std::vector<int32_t> coverageBits{1, 1, 2, 4, 8, 16, 32, 1, 2};
    REQUIRE(graphic->draws.size() == coverageBits.size());
    for (size_t i = 0; i < graphic->draws.size(); ++i) {
        const auto &config = graphic->draws[i];
        const auto clip = i < 4 ? StencilBits::geometryMask : StencilBits::none;
        CHECK(config.stencilReadMask == (clip | coverageBits[i]));
        CHECK(config.stencilReadReference == clip);
        CHECK(config.stencilWriteMask == coverageBits[i]);
    }
}

TEST_CASE("Layer groups preserve render-pass indices and share only matching targets", "[layer-group]") {
    Fixture f;
    auto first = pass(7), second = pass(-2), third = pass(7);
    auto stencil = RenderPassStencilOptions();
    stencil.clearBefore.clearMask = StencilBits::vectorClip;
    stencil.write.writeMask = StencilBits::vectorClip;
    first->setStencilOptions(stencil);
    RenderPassStencilOptions readStencil;
    readStencil.read.readMask = StencilBits::vectorClip;
    third->setStencilOptions(readStencil);
    second->setScissoringRect(RectI(1, 2, 3, 4));
    f.child->passes = {first, second, third};
    auto result = f.layer->buildRenderPasses();
    REQUIRE(result.size() == 5);
    REQUIRE(f.context->targets.size() == 2);
    CHECK(result[0]->getRenderPassConfig().renderPassIndex == -2);
    CHECK(result[1]->getRenderPassConfig().renderPassIndex == -2);
    CHECK_FALSE(result[1]->getRenderPassConfig().renderTarget);
    CHECK(result[1]->getRenderObjects()[0]->isScreenSpaceCoords());
    CHECK(result[2]->getRenderPassConfig().renderTarget == result[3]->getRenderPassConfig().renderTarget);
    CHECK(result[0]->getRenderPassConfig().renderTarget != result[2]->getRenderPassConfig().renderTarget);
    CHECK(result[2]->getRenderObjects() == first->getRenderObjects());
    CHECK(std::dynamic_pointer_cast<RenderPass>(result[2])->getStencilOptions() == stencil);
    REQUIRE(result[0]->getScissoringRect());
    CHECK(result[0]->getScissoringRect()->x == 1);
    CHECK(result[4]->getRenderPassConfig().renderPassIndex == 7);
    CHECK_FALSE(result[4]->getRenderPassConfig().renderTarget);
    CHECK_FALSE(first->getRenderPassConfig().renderTarget);

    auto removed = result[0]->getRenderPassConfig().renderTarget;
    f.child->passes = {first};
    f.layer->buildRenderPasses();
    CHECK(f.context->targets.size() == 1);
    CHECK(f.graphics->quads[0]->clears == 1);
    f.child->passes.clear();
    CHECK(f.layer->buildRenderPasses().empty());
    CHECK(f.context->targets.empty());
}

TEST_CASE("3D layer groups cache and invalidate each render-pass index", "[layer-group]") {
    Fixture f(true);
    REQUIRE(f.child->map->is3d());
    f.child->passes = {pass(0), pass(2)};
    REQUIRE(f.layer->buildRenderPasses().size() == 4);
    REQUIRE(f.context->targets.size() == 2);
    for (const auto &[name, target] : f.context->targets) target->didRender();
    f.layer->buildRenderPasses();
    for (const auto &[name, target] : f.context->targets) CHECK_FALSE(target->needsRender());

    SECTION("Child invalidation refreshes every index") { f.child->map->invalidate(); }
    SECTION("Camera changes refresh every index") { f.map->getCamera()->setRotation(20, false); f.map->getCamera()->update(); }
    SECTION("Viewport changes refresh every index") { f.context->size = Vec2I(200, 300); }
    f.layer->buildRenderPasses();
    for (const auto &[name, target] : f.context->targets) CHECK(target->needsRender());
}

TEST_CASE("Layer groups release caches on fallback and lifecycle transitions", "[layer-group]") {
    Fixture f(true);
    auto original = pass(1);
    f.child->passes = {original};
    f.layer->buildRenderPasses();
    REQUIRE(f.context->targets.size() == 1);

    SECTION("Compute passes keep their original rendering path") {
        f.child->computes = {std::make_shared<ComputePass>(std::vector<std::shared_ptr<ComputeObjectInterface>>{})};
        CHECK(f.layer->buildRenderPasses() == f.child->passes);
        CHECK(f.layer->buildComputePasses() == f.child->computes);
    }
    SECTION("Explicit output target falls back") {
        f.child->passes = {std::make_shared<RenderPass>(RenderPassConfig(1, false, std::make_shared<Target>(), 0, 0, 0, 0), original->getRenderObjects())};
        CHECK(f.layer->buildRenderPasses() == f.child->passes);
    }
    SECTION("Depth snapshots fall back") {
        original->setRequiresDepthTexture(true);
        CHECK(f.layer->buildRenderPasses() == f.child->passes);
    }
    SECTION("External depth testing falls back without losing its target") {
        auto depth = std::make_shared<Target>();
        original->setDepthTestTarget(depth);
        CHECK(f.layer->buildRenderPasses() == f.child->passes);
        CHECK(original->getDepthTestTarget() == depth);
    }
    SECTION("Hide releases all targets") { f.layer->hide(); CHECK(f.layer->buildRenderPasses().empty()); }
    SECTION("Pause releases all targets") { f.layer->pause(); }
    SECTION("Texture allocation failure falls back") {
        f.context->targets.begin()->second->failTexture = true;
        CHECK(f.layer->buildRenderPasses() == f.child->passes);
    }
    CHECK(f.context->targets.empty());
}

TEST_CASE("Cross-index stencil dependencies keep direct rendering", "[layer-group]") {
    Fixture f;
    auto writer = pass(0), reader = pass(1);
    RenderPassStencilOptions write, read;
    write.write.writeMask = StencilBits::vectorClip;
    read.read.readMask = StencilBits::vectorClip;
    writer->setStencilOptions(write);
    reader->setStencilOptions(read);
    f.child->passes = {writer, reader};
    CHECK(f.layer->buildRenderPasses() == f.child->passes);
    CHECK(f.context->targets.empty());
}

TEST_CASE("Group invalidation stays independent in the map scene", "[layer-group]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto context = std::make_shared<Context>();
    auto map = MapInterface::create(std::make_shared<GraphicsFactory>(), std::make_shared<ShaderFactory>(), context,
        MapConfig(CoordinateSystemFactory::getEpsg3857System()), scheduler, 160, false);
    auto first = std::make_shared<Layer>(), second = std::make_shared<Layer>();
    first->passes = {pass(0)};
    second->passes = {pass(0)};
    auto group = LayerGroupInterface::create({first}, true);
    auto other = LayerGroupInterface::create({second}, true);
    map->addLayer(group->asLayerInterface());
    map->addLayer(other->asLayerInterface());
    scheduler->drain();
    map->resume();
    map->prepare();
    REQUIRE(context->targets.size() == 2);
    for (const auto &[name, target] : context->targets) target->didRender();
    first->map->invalidate();
    map->prepare();
    int dirtyTargets = 0;
    for (const auto &[name, target] : context->targets) dirtyTargets += target->needsRender();
    CHECK(dirtyTargets == 1);
    map->invalidate();
    map->prepare();
    for (const auto &[name, target] : context->targets) CHECK(target->needsRender());
    map->destroy();
    CHECK(context->targets.empty());
}

TEST_CASE("Unavailable render targets keep direct passes", "[layer-group]") {
    Fixture f;
    f.context->failTarget = true;
    f.child->passes = {pass(1)};
    CHECK(f.layer->buildRenderPasses() == f.child->passes);
    CHECK(f.context->targets.empty());
}

namespace {
class TouchLayer final : public SimpleLayerInterface, public SimpleTouchInterface,
                         public std::enable_shared_from_this<TouchLayer> {
public:
    TouchLayer(int id, std::vector<int> &events) : id(id), events(events) {}
    void onAdded(const std::shared_ptr<MapInterface> &map, int32_t index) override {
        this->map = map;
        map->getTouchHandler()->insertListener(shared_from_this(), index);
    }
    void onRemoved() override {
        if (auto handler = map->getTouchHandler()) handler->removeListener(shared_from_this());
    }
    bool onScroll(const Vec2F &, float) override {
        if (hidden) return false;
        events.push_back(id);
        return consume;
    }
    bool onClickConfirmed(const Vec2F &pos) override { return onScroll(pos, 0); }
    void clearTouch() override { ++clears; }
    void hide() override { hidden = true; }
    void show() override { hidden = false; }
    LayerReadyState isReadyToRenderOffscreen() override { return ready; }
    std::shared_ptr<MapInterface> map;
    LayerReadyState ready = LayerReadyState::READY;
    bool hidden = false, consume = false;
    int clears = 0;
private:
    int id;
    std::vector<int> &events;
};
}

TEST_CASE("Group touch listeners occupy one map slot and preserve child visibility", "[layer-group]") {
    Fixture f;
    std::vector<int> events;
    auto first = std::make_shared<TouchLayer>(0, events);
    auto second = std::make_shared<TouchLayer>(1, events);
    auto third = std::make_shared<TouchLayer>(2, events);
    auto overlay = std::make_shared<TouchLayer>(3, events);
    auto group = LayerGroupInterface::create({first, second, third}, false);
    auto layer = group->asLayerInterface();
    layer->onAdded(f.map, 0);
    overlay->onAdded(f.map, 1);
    auto scroll = [&] {
        events.clear();
        f.map->getTouchHandler()->onTouchEvent(TouchEvent({Vec2F(10, 10)}, 1, TouchAction::SCROLL, std::nullopt));
    };
    overlay->consume = true;
    scroll();
    CHECK(events == std::vector<int>{3});
    overlay->consume = false;
    scroll();
    CHECK(events == std::vector<int>{3, 2, 1, 0});

    SECTION("Later registrations stay inside the group") {
        first->map->getTouchHandler()->removeListener(first);
        first->map->getTouchHandler()->addListener(first);
        scroll();
        CHECK(events == std::vector<int>{3, 0, 2, 1});
    }
    SECTION("Hiding clears gestures, skips readiness, and preserves child state") {
        second->hide();
        first->ready = LayerReadyState::ERROR;
        CHECK(layer->isReadyToRenderOffscreen() == LayerReadyState::ERROR);
        layer->hide();
        CHECK(first->clears == 1);
        CHECK(second->clears == 1);
        CHECK(third->clears == 1);
        CHECK(layer->isReadyToRenderOffscreen() == LayerReadyState::READY);
        CHECK(layer->buildRenderPasses().empty());
        scroll();
        CHECK(events == std::vector<int>{3});
        auto childDispatcher = std::dynamic_pointer_cast<TouchInterface>(first->map->getTouchHandler());
        REQUIRE(childDispatcher);
        CHECK_FALSE(childDispatcher->onClickConfirmed(Vec2F(10, 10)));
        layer->show();
        CHECK(second->hidden);
        CHECK(layer->isReadyToRenderOffscreen() == LayerReadyState::ERROR);
        scroll();
        CHECK(events == std::vector<int>{3, 2, 0});
    }
    SECTION("Consumed child events do not reach lower children") {
        third->consume = true;
        scroll();
        CHECK(events == std::vector<int>{3, 2});
    }
    layer->onRemoved();
    scroll();
    CHECK(events == std::vector<int>{3});
    CHECK_FALSE(first->map->getTouchHandler());
    overlay->onRemoved();
}

TEST_CASE("Touch registration does not create a group ownership cycle", "[layer-group]") {
    Fixture f;
    std::vector<int> events;
    auto child = std::make_shared<TouchLayer>(0, events);
    auto group = LayerGroupInterface::create({child}, false);
    const std::weak_ptr<LayerGroupInterface> weakGroup = group;
    const std::weak_ptr<TouchLayer> weakChild = child;
    auto scheduler = std::dynamic_pointer_cast<TestScheduler>(f.map->getScheduler());
    f.map->addLayer(group->asLayerInterface());
    scheduler->drain();
    child.reset();
    group.reset();
    SECTION("Explicit teardown") { f.map->destroy(); }
    SECTION("Releasing the owner without teardown") { f.map.reset(); }
    CHECK(weakGroup.expired());
    CHECK(weakChild.expired());
}

TEST_CASE("Touch handlers retain listeners inserted below all existing priorities", "[layer-group][touch]") {
    DefaultTouchHandler handler(std::make_shared<TestScheduler>(), 160);
    std::vector<int> events;
    auto first = std::make_shared<TouchLayer>(1, events), second = std::make_shared<TouchLayer>(2, events);
    handler.insertListener(first, -1);
    handler.insertListener(second, -2);
    handler.onTouchEvent(TouchEvent({Vec2F(10, 10)}, 1, TouchAction::SCROLL, std::nullopt));
    CHECK(events == std::vector<int>{1, 2});
}

TEST_CASE("Internal camera listeners stay below the complete public layer priority range", "[touch][orbit-review-six]") {
    auto handler = std::make_shared<DefaultTouchHandler>(std::make_shared<TestScheduler>(), 160);
    std::vector<int> events;
    auto native = std::make_shared<TouchLayer>(1, events), xr = std::make_shared<TouchLayer>(2, events);
    auto lowest = std::make_shared<TouchLayer>(3, events), negative = std::make_shared<TouchLayer>(4, events);
    auto added = std::make_shared<TouchLayer>(5, events);
    TouchHandlerInternalAccess::insert(handler, xr, TouchHandlerInternalAccess::Priority::xrCamera);
    TouchHandlerInternalAccess::insert(handler, native, TouchHandlerInternalAccess::Priority::nativeCamera);
    handler->insertListener(lowest, std::numeric_limits<int32_t>::min());
    handler->insertListener(negative, -3);
    handler->addListener(added);
    const auto scroll = [&] {
        events.clear();
        handler->onTouchEvent({{Vec2F(10, 10)}, 1, TouchAction::SCROLL, std::nullopt});
    };
    scroll();
    CHECK(events == std::vector<int>{5, 4, 3, 2, 1});
    handler->removeListener(xr);
    TouchHandlerInternalAccess::insert(handler, xr, TouchHandlerInternalAccess::Priority::xrCamera);
    scroll();
    CHECK(events == std::vector<int>{5, 4, 3, 2, 1});
}

TEST_CASE("Terrain backgrounds handle unsupported and unavailable displaced geometry", "[terrain-height-field]") {
    Fixture f(true);
    const bool capability = GENERATE(false, true);
    f.graphics->tessellation = capability;
    f.graphics->failDisplacedQuad = true;
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                               RasterDemEncoding::MAPBOX);
    auto description = std::make_shared<BackgroundVectorLayerDescription>(
        "background", BackgroundVectorStyle(nullptr, nullptr, nullptr), std::nullopt, nullptr);
    auto background = std::make_shared<Tiled2dMapVectorBackgroundSubLayer>(description, nullptr, provider);
    background->onAdded(f.map, 0);
    auto scheduler = std::static_pointer_cast<TestScheduler>(f.map->getScheduler());
    scheduler->drain();
    // Exercise late source replacement too; neither path may enable unsupported geometry.
    background->setTerrain(nullptr, nullptr);
    background->setTerrain(provider, nullptr);
    const RectCoord bounds(Coord(3857, 0, 1000, 0), Coord(3857, 1000, 0, 0));
    background->onElevationTilesUpdated({Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 1),
        std::make_shared<Texture>(), {}, TileState::VISIBLE, 0)});
    scheduler->drain();
    CHECK(background->isTerrainBackgroundUpToDate());
    CHECK_FALSE(background->hasTerrainBackground());
    CHECK(f.graphics->displacedQuadRequests == (capability ? 1 : 0));
    const auto passes = background->buildRenderPasses();
    REQUIRE(passes.size() == 1);
    CHECK(passes.front()->getRenderObjects().size() == 1);
    background->onRemoved();
}

TEST_CASE("Terrain background patches wait for complete field coverage", "[terrain-height-field]") {
    Fixture f(true);
    f.graphics->tessellation = true;
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto scheduler = std::static_pointer_cast<TestScheduler>(f.map->getScheduler());
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                               RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, 3857, 256);
    auto description = std::make_shared<BackgroundVectorLayerDescription>(
        "background", BackgroundVectorStyle(nullptr, nullptr, nullptr), std::nullopt, nullptr);
    auto background = std::make_shared<Tiled2dMapVectorBackgroundSubLayer>(description, nullptr, provider);
    background->onAdded(f.map, 0);
    background->setTerrain(provider, field);
    const RectCoord bounds(Coord(3857, 0, 100, 0), Coord(3857, 100, 0, 0));
    const auto tile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 1),
        std::make_shared<Texture>(256), {}, TileState::VISIBLE, 0);
    field->onTilesUpdated({tile});
    field->buildRenderPasses();
    background->onElevationTilesUpdated({tile});
    scheduler->drain();
    REQUIRE_FALSE(field->isDraped(bounds));
    CHECK(background->buildRenderPasses().front()->getRenderObjects().size() == 1);

    const RectCoord parentBounds(Coord(3857, -1000, 1000, 0), Coord(3857, 1000, -1000, 0));
    const auto parent = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(parentBounds, 0, 0, 0, 10, 10), 1),
        std::make_shared<Texture>(256), {}, TileState::VISIBLE, 0);
    field->onTilesUpdated({parent, tile});
    field->buildRenderPasses();
    background->onElevationReferenceChanged();
    scheduler->drain();
    REQUIRE(field->isDraped(bounds));
    CHECK(background->buildRenderPasses().front()->getRenderObjects().size() == 2);

    // A tile ten zoom levels below the DEM requests 512 segments across its
    // whole mesh. Its covered area must remain visible when that spacing is safe.
    const RectCoord coarseBounds(Coord(3857, 0, 50000, 0), Coord(3857, 50000, 0, 0));
    const auto coarse = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(coarseBounds, 0, 0, 0, 5, 5), 1),
        std::make_shared<Texture>(256), {}, TileState::VISIBLE, 0);
    const RectCoord coarseParentBounds(Coord(3857, -50000, 150000, 0), Coord(3857, 150000, -50000, 0));
    const auto coarseParent = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(coarseParentBounds, 0, 0, 0, 5, 5), 1),
        std::make_shared<Texture>(256), {}, TileState::VISIBLE, 0);
    field->onTilesUpdated({coarseParent, tile});
    field->buildRenderPasses();
    provider->onTilesUpdated({coarseParent, tile});
    REQUIRE(field->isDraped(coarseBounds, 512));
    REQUIRE_FALSE(field->isDraped(coarseBounds, 32));
    background->onElevationTilesUpdated({tile, coarse});
    scheduler->drain();
    CHECK(background->buildRenderPasses().front()->getRenderObjects().size() == 3);

    field->onTilesUpdated({tile});
    field->buildRenderPasses();
    background->onElevationReferenceChanged();
    scheduler->drain();
    CHECK(background->buildRenderPasses().front()->getRenderObjects().size() == 1);
    background->onRemoved();
    field->clear();
}

TEST_CASE("Terrain background snapshots remain coherent during concurrent terrain updates", "[terrain-height-field][concurrency]") {
    Fixture f(true);
    f.graphics->tessellation = true;
    f.context->supportsTerrainTargets = true;
    f.map = MapInterface::create(f.graphics, std::make_shared<ShaderFactory>(), f.context,
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), std::make_shared<TestScheduler>(), 160, true);
    auto scheduler = std::static_pointer_cast<TestScheduler>(f.map->getScheduler());
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(), 1.0,
                                                               RasterDemEncoding::MAPBOX);
    auto field = std::make_shared<TerrainHeightField>(f.map, provider, 3857, 256);
    const RectCoord parentBounds(Coord(3857, -1000, 1000, 0), Coord(3857, 1000, -1000, 0));
    const auto parent = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(parentBounds, 0, 0, 0, 10, 10), 1),
        std::make_shared<Texture>(256), {}, TileState::VISIBLE, 0);
    const RectCoord bounds(Coord(3857, 0, 100, 0), Coord(3857, 100, 0, 0));
    const auto tile = Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 1),
        std::make_shared<Texture>(256), {}, TileState::VISIBLE, 0);
    field->onTilesUpdated({parent, tile});
    REQUIRE_FALSE(field->buildRenderPasses().empty());
    auto description = std::make_shared<BackgroundVectorLayerDescription>(
        "background", BackgroundVectorStyle(nullptr, nullptr, nullptr), std::nullopt, nullptr);
    auto background = std::make_shared<Tiled2dMapVectorBackgroundSubLayer>(description, nullptr, provider, field);
    background->onAdded(f.map, 0);
    scheduler->drain();
    REQUIRE(background->buildRenderPasses().front()->getRenderObjects().size() == 1);
    background->onElevationTilesUpdated({tile});
    scheduler->drain();
    REQUIRE(background->buildRenderPasses().front()->getRenderObjects().size() == 2);

    std::atomic<bool> readerStarted{false};
    std::atomic<bool> done{false};
    std::atomic<bool> invalidSnapshot{false};
    size_t snapshots = 0;
    std::thread reader([&] {
        while (!done.load()) {
            for (int overload = 0; overload < 2; ++overload) {
                const auto passes = overload == 0 ? background->buildRenderPasses()
                    : background->buildRenderPasses(std::unordered_set<Tiled2dMapTileInfo>{});
                if (passes.size() != 1 || !passes.front()) {
                    invalidSnapshot.store(true);
                    continue;
                }
                const auto objects = passes.front()->getRenderObjects();
                if (objects.size() < 1 || objects.size() > 2 ||
                    std::any_of(objects.begin(), objects.end(), [](const auto &object) { return !object; })) {
                    invalidSnapshot.store(true);
                }
                ++snapshots;
            }
            readerStarted.store(true);
        }
    });
    while (!readerStarted.load()) std::this_thread::yield();
    for (int update = 0; update < 1000; ++update) {
        background->onElevationTilesUpdated(update % 2 == 0 ? VectorSet<Tiled2dMapRasterTileInfo>{}
                                                           : VectorSet<Tiled2dMapRasterTileInfo>{tile});
        scheduler->drain();
    }
    done.store(true);
    reader.join();
    CHECK(snapshots > 0);
    CHECK_FALSE(invalidSnapshot.load());
    CHECK(background->isTerrainBackgroundUpToDate());
    background->onRemoved();
    field->clear();
}

TEST_CASE("A settled empty DEM selection is ready without height-field content", "[terrain-height-field]") {
    Fixture f(true);
    f.context->supportsTerrainTargets = true;
    const auto dem = DefaultTiled2dMapLayerConfigs::webMercatorCustom(
        "dem", "https://example.com/dem/{z}/{x}/{y}", std::nullopt, 0, 2);
    auto layer = std::make_shared<TestGeometryLayer>(dem, false);
    layer->useTestProgram();
    auto terrain = terrainForMap(f.map);
    REQUIRE(terrain);
    int sourceOwner = 0;
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(f.map->getCoordinateConverterHelper(),
                                                                  1.0, RasterDemEncoding::MAPBOX);
    terrain->setSource(&sourceOwner, MapTerrain::SourceKind::vectorStyle, 0, provider, 3857);
    layer->onAdded(f.map, 1);
    auto scheduler = std::static_pointer_cast<TestScheduler>(f.map->getScheduler());
    scheduler->drain();
    REQUIRE(terrain->heightField());
    terrain->onTilesUpdated(&sourceOwner, {});
    scheduler->drain();
    terrain->buildRenderPasses();
    scheduler->drain();
    CHECK_FALSE(terrain->heightField()->hasContent());
    CHECK(terrain->heightField()->isUpToDate());
    CHECK(std::static_pointer_cast<LayerInterface>(layer)->isReadyToRenderOffscreen() == LayerReadyState::READY);
    CHECK(layer->sourceCount() == 0);
    layer->onRemoved();
    terrain->removeSource(&sourceOwner);
    scheduler->drain();
}

TEST_CASE("Extrusion style buffers update only when their inputs change", "[fill-extrusion]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto shaders = std::make_shared<ShaderFactory>();
    auto map = MapInterface::create(std::make_shared<GraphicsFactory>(), shaders, std::make_shared<Context>(),
        MapConfig(CoordinateSystemFactory::getEpsg3857System()), scheduler, 160, false);
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("extrusion", R"({
        "version":8,"sources":{"buildings":{"type":"geojson","data":{"type":"FeatureCollection","features":[]}}},
        "layers":[{"id":"buildings","source":"buildings","type":"fill-extrusion",
        "paint":{"fill-extrusion-height":40,"fill-extrusion-vertical-scale":["coalesce",["global-state","scale"],1]}}]
    })", nullptr, {}, strings, {});
    REQUIRE(parsed.mapDescription);
    auto state = std::make_shared<Tiled2dMapVectorStateManager>(*strings);
    const RectCoord bounds(Coord(4326, -1, 1, 0), Coord(4326, 1, -1, 0));
    auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::POLYGON, FeatureContext::mapType{}, 1);
    auto geometry = std::make_shared<GeoJsonGeometry>(feature,
        std::vector<std::vector<Coord>>{{{4326, 0, 0, 0}, {4326, 0.01, 0, 0}, {4326, 0.01, 0.01, 0}, {4326, 0, 0, 0}}},
        std::vector<std::vector<std::vector<Coord>>>{{}});
    auto data = std::make_shared<std::vector<Tiled2dMapVectorTileInfo::FeatureTuple>>();
    data->emplace_back(feature, std::make_shared<VectorTileGeometryHandler>(geometry, bounds, map->getCoordinateConverterHelper()));
    Actor<Tiled2dMapVectorPolygonExtrusionTile> tile(std::make_shared<Mailbox>(scheduler), map,
        std::weak_ptr<Tiled2dMapVectorLayer>{}, Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 0),
        WeakActor<Tiled2dMapVectorLayerTileCallbackInterface>{},
        std::dynamic_pointer_cast<PolygonExtrusionVectorLayerDescription>(parsed.mapDescription->layers[0]),
        std::make_shared<Epsg3857Tiled2dMapLayerConfig>("buildings", ""), state);
    tile.unsafe()->setVectorTileData(data);
    scheduler->drain();
    tile.unsafe()->update();
    const auto uploads = shaders->extrusionShader->uploads;
    REQUIRE(uploads > 0);
    tile.unsafe()->update();
    CHECK(shaders->extrusionShader->uploads == uploads);
    state->setGlobalState({{"scale", VectorLayerFeatureInfoValue({}, 2.0, {}, {}, {}, {}, {})}});
    tile.unsafe()->update();
    CHECK(shaders->extrusionShader->uploads == uploads + 1);
    tile.unsafe()->update();
    CHECK(shaders->extrusionShader->uploads == uploads + 1);
}
