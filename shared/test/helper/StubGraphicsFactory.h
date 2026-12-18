#pragma once
#include "GraphicsObjectFactoryInterface.h"

class StubGraphicsFactory : public GraphicsObjectFactoryInterface {
public:
  bool textureDecoding = false;
  bool supportsTextureDecoding() override { return textureDecoding; }
  std::shared_ptr<TextureHolderInterface> decodeTexture(const ::djinni::DataRef &, bool) override { return {}; }
  bool hardwareTessellation = false;
  bool supportsHardwareTessellation() override { return hardwareTessellation; }
  std::shared_ptr<MutableTextureHolderInterface>
  createMutableTextureHolder(const ::djinni::DataRef &, int32_t,
                             int32_t) override {
    return {};
  }
  std::shared_ptr<Quad2dInterface>
  createQuad(const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<TexturedPolygonInterface> createTexturedPolygon(
      const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<Quad2dInterface> createQuadTessellated(
      const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<Quad2dInterface> createQuadTessellatedDisplaced(
      const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<Polygon2dInterface>
  createPolygon(const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<Polygon2dInterface> createPolygonTessellated(
      const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<IcosahedronInterface> createIcosahedronObject(
      const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<TriangleMeshInterface> createTriangleMesh(
      const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<RenderTargetCompositeInterface> createRenderTargetComposite() override {
    return {};
  }
  std::shared_ptr<Quad2dInstancedInterface> createQuadInstanced(
      const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<Quad2dStretchedInstancedInterface>
  createQuadStretchedInstanced(
      const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<LineGroup2dInterface>
  createLineGroup(const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<PolygonGroup2dInterface>
  createPolygonGroup(const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<PolygonExtrusionPatternGroup2dInterface> createPolygonExtrusionPatternGroup(
      const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
  std::shared_ptr<PolygonPatternGroup2dInterface> createPolygonPatternGroup(
      const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<Quad2dInterface> createQuadMask(bool) override { return {}; }
  std::shared_ptr<Polygon2dInterface> createPolygonMask(bool) override {
    return {};
  }
  std::shared_ptr<Polygon2dInterface>
  createPolygonMaskTessellated(bool) override {
    return {};
  }
  std::shared_ptr<TextInterface>
  createText(const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
  std::shared_ptr<TextInstancedInterface> createTextInstanced(
      const std::shared_ptr<ShaderProgramInterface> &) override {
    return {};
  }
};
