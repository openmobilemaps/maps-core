#include "LayerRenderCache.h"
#include "MapCameraInterface.h"
#include "CameraInterface.h"
#include "AlphaShaderInterface.h"
#include "OpenGlRenderingContextInterface.h"
#include "OpenGlRenderTargetInterface.h"
#include "TextureFilterType.h"
#include "RenderObject.h"
#include "RenderPass.h"
#include <atomic>

namespace {
std::string nextTargetName() {
    static std::atomic<uint64_t> nextId{0};
    return "layer-group-" + std::to_string(nextId++);
}
}

LayerRenderCache::LayerRenderCache() : targetName(nextTargetName()) {}

std::vector<std::shared_ptr<RenderPassInterface>> LayerRenderCache::render(
    const std::shared_ptr<MapInterface> &map,
    const std::vector<std::shared_ptr<RenderPassInterface>> &passes, bool invalidated) {
    auto context = map->getRenderingContext();
    auto size = context->getViewportSize();
    if (size.x <= 0 || size.y <= 0) {
        clear(map);
        return {};
    }
    if (!target) {
        if (auto gl = context->asOpenGlRenderingContext()) {
            target = gl->getCreateRenderTarget(targetName, TextureFilterType::NEAREST, Color(0, 0, 0, 0), true)
                         ->asRenderTargetInterface();
        } else {
            target = context->getCreateOffscreenRenderTarget(targetName);
        }
        if (!target) return passes;
        target->setCached(true);
    }
    auto texture = target->getTexture(size);
    if (!texture) {
        clear(map);
        return passes;
    }
    if (quad && (size.x != lastSize.x || size.y != lastSize.y)) {
        // OpenGL texture attachments cache the texture id, which changes on resize.
        quad->asGraphicsObject()->clear();
        quad.reset();
    }
    auto camera = map->getCamera()->asCameraInterface();
    auto matrix = camera->getVpMatrix();
    auto origin = camera->getOrigin();
    auto scale = camera->getScalingFactor();
    if (matrix != lastMatrix || origin.x != lastOrigin.x || origin.y != lastOrigin.y || origin.z != lastOrigin.z ||
        scale != lastScale || size.x != lastSize.x || size.y != lastSize.y) {
        invalidated = true;
        lastMatrix = std::move(matrix);
        lastOrigin = origin;
        lastScale = scale;
        lastSize = size;
    }
    if (invalidated) target->invalidate();

    if (!quad) {
        auto shader = map->getShaderFactory()->createAlphaShader();
        shader->updateAlpha(1.0f);
        quad = map->getGraphicsObjectFactory()->createQuad(shader->asShaderProgramInterface());
        // OpenGL framebuffer textures use a bottom-left origin; Metal uses top-left.
        auto uv = target->asGlRenderTargetInterface() ? RectD(0, 1, 1, -1) : RectD(0, 0, 1, 1);
        quad->setFrame(Quad3dD(Vec3D(-1, 1, 0), Vec3D(1, 1, 0), Vec3D(1, -1, 0), Vec3D(-1, -1, 0)),
                       uv, Vec3D(0, 0, 0), false);
        quad->asGraphicsObject()->setDebugLabel("LayerGroup composite");
    }
    quad->loadTexture(context, texture);
    if (!quad->asGraphicsObject()->isReady()) quad->asGraphicsObject()->setup(context);

    std::vector<std::shared_ptr<RenderPassInterface>> result;
    for (const auto &pass : passes) {
        auto config = pass->getRenderPassConfig();
        config.renderTarget = target;
        auto routed = std::make_shared<RenderPass>(config, pass->getRenderObjects(), pass->getMaskingObject());
        routed->setScissoringRect(pass->getScissoringRect());
        if (auto concrete = std::dynamic_pointer_cast<RenderPass>(pass)) routed->setStencilOptions(concrete->getStencilOptions());
        result.push_back(routed);
    }
    result.push_back(std::make_shared<RenderPass>(RenderPassConfig(passes.front()->getRenderPassConfig().renderPassIndex, false, nullptr, 0, 0, 0, 0),
        std::vector<std::shared_ptr<RenderObjectInterface>>{std::make_shared<RenderObject>(quad->asGraphicsObject(), true)}));
    return result;
}


void LayerRenderCache::clear(const std::shared_ptr<MapInterface> &map) {
    if (quad) quad->asGraphicsObject()->clear();
    quad.reset();
    if (target && map) map->getRenderingContext()->deleteOffscreenRenderTarget(targetName);
    target.reset();
}
