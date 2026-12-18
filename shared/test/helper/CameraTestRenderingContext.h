#pragma once
#include "RenderingContextInterface.h"
#include "Vec2I.h"
#include <catch2/catch_test_macros.hpp>
#include <cassert>
#include <cstdlib>

class CameraTestRenderingContext : public RenderingContextInterface {
  public:
    void onSurfaceCreated() override {}
    void setViewportSize(const Vec2I &size) override { viewportSize = size; }
    Vec2I getViewportSize() override { return viewportSize; }
    void setBackgroundColor(const Color &) override {}
    void setCulling(RenderingCullMode) override {}
    void setupDrawFrame(int64_t, const Vec3D &, double, const LogarithmicDepthSettings &) override {}
    bool setDepthTestTarget(const std::shared_ptr<RenderTargetInterface> &target) override {
        ++depthTargetChanges;
        return !target || supportsExternalDepth;
    }
    int depthTargetChanges = 0;
    bool supportsExternalDepth = false;
    void prepareDepthTexture() override { ++depthCaptures; }
    int depthCaptures = 0;
    djinni::DataRef getDepthSnapshotData() override { return djinni::DataRef(size_t(0)); }
    Vec2I getDepthSnapshotSize() override { return {0, 0}; }
    void preRenderStencilMask() override {}
    void postRenderStencilMask() override {}
    void clearStencilMask(int32_t) override {}
    void setupStencilWriteMask(int32_t, int32_t) override {}
    void applyScissorRect(const std::optional<RectI> &) override {}
    std::shared_ptr<RenderTargetInterface> getCreateOffscreenRenderTarget(const std::string &) override { return nullptr; }
    void deleteOffscreenRenderTarget(const std::string &) override {}
    std::vector<std::shared_ptr<RenderTargetInterface>> getOffscreenRenderTargets() override { return {}; }
    std::shared_ptr<RenderTargetInterface> getCreateTerrainHeightFieldTarget(const std::string &, const Vec2I &) override { return nullptr; }
    void setTerrainHeightField(const std::vector<std::shared_ptr<TextureHolderInterface>> &, const std::vector<RectD> &, float) override {}
    std::shared_ptr<OpenGlRenderingContextInterface> asOpenGlRenderingContext() override { return nullptr; }

  private:
    Vec2I viewportSize{1000, 1000};
};
