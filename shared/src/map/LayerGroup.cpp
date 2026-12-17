#include "LayerGroupInterface.h"
#include "ScopedMapInterface.h"
#include "SimpleLayerInterface.h"
#include "LayerRenderCache.h"
#include "LayerGroupTouchHandler.h"
#include "RenderPass.h"
#include <atomic>
#include <algorithm>
#include "RenderObjectInterface.h"
#include <stdexcept>
#include <mutex>
#include <map>
#include <unordered_set>

namespace {
class LayerGroup final : public LayerGroupInterface, public SimpleLayerInterface,
                         public std::enable_shared_from_this<LayerGroup> {
public:
    LayerGroup(std::vector<std::shared_ptr<LayerInterface>> layers, bool cached)
        : layers(std::move(layers)), cached(cached) {
        std::unordered_set<LayerInterface *> seen;
        for (const auto &layer : this->layers) {
            if (!layer || !seen.insert(layer.get()).second || std::dynamic_pointer_cast<LayerGroupInterface>(layer)) {
                throw std::invalid_argument("Layer groups require distinct, non-null, non-group children");
            }
        }
    }

    std::shared_ptr<LayerInterface> asLayerInterface() override { return shared_from_this(); }

    void invalidate() override {
        dirty = true;
        if (auto map = attachedMap()) map->invalidate();
    }

    void onAdded(const std::shared_ptr<MapInterface> &map, int32_t index) override {
        {
            std::lock_guard<std::mutex> lock(attachmentMutex);
            if (!mapInterface.expired()) throw std::logic_error("Layer group is already attached");
            mapInterface = map;
        }
        auto parentTouch = map->getTouchHandler();
        parentTouchHandler = parentTouch;
        touchHandler = std::make_shared<LayerGroupTouchHandler>(parentTouch);
        touchHandler->setEnabled(!hidden);
        if (parentTouch) parentTouch->insertListener(touchHandler, index);
        childMap = std::make_shared<ScopedMapInterface>(map, [weakSelf = weak_from_this()] {
            if (auto self = weakSelf.lock()) self->invalidate();
        }, touchHandler, index);
        int32_t childIndex = 0;
        for (const auto &layer : layers) layer->onAdded(childMap, childIndex++);
        invalidate();
    }

    void onRemoved() override {
        if (touchHandler) touchHandler->setEnabled(false);
        if (auto parent = parentTouchHandler.lock()) parent->removeListener(touchHandler);
        for (const auto &layer : layers) layer->onRemoved();
        clearCache();
        computePasses.clear();
        childMap.reset();
        touchHandler.reset();
        parentTouchHandler.reset();
        std::lock_guard<std::mutex> lock(attachmentMutex);
        mapInterface.reset();
    }

    void update() override {
        // CPU updates remain live: tile loading and animation callbacks can invalidate the image.
        for (const auto &layer : layers) layer->update();
    }

    std::vector<std::shared_ptr<ComputePassInterface>> buildComputePasses() override { return computePasses; }

    std::vector<std::shared_ptr<RenderPassInterface>> buildRenderPasses() override {
        computePasses.clear();
        if (hidden) {
            clearCache();
            return {};
        }
        auto map = attachedMap();
        if (!map) return {};
        std::vector<std::shared_ptr<RenderPassInterface>> passes;
        for (const auto &layer : layers) {
            auto childPasses = layer->buildRenderPasses();
            passes.insert(passes.end(), childPasses.begin(), childPasses.end());
            auto childComputePasses = layer->buildComputePasses();
            computePasses.insert(computePasses.end(), childComputePasses.begin(), childComputePasses.end());
        }
        // Depth and cross-target dependencies must stay in the normal rendering path.
        bool canCache = cached && computePasses.empty();
        std::map<int32_t, uint8_t> stencilByIndex;
        for (const auto &pass : passes) {
            auto concrete = std::dynamic_pointer_cast<RenderPass>(pass);
            const auto config = pass->getRenderPassConfig();
            if (config.renderTarget || (concrete && (concrete->requiresDepthTexture() || concrete->getDepthTestTarget()))) canCache = false;
            // A stencil writer in another index cannot populate this index's retained target.
            const auto stencil = concrete ? concrete->getStencilOptions() : RenderPassStencilOptions();
            auto &bits = stencilByIndex[config.renderPassIndex];
            if ((bits & stencil.read.readMask) != stencil.read.readMask) canCache = false;
            const auto masks = stencil.resolveMasks(pass->getMaskingObject() != nullptr, config.isPassMasked);
            const auto objects = pass->getRenderObjects();
            if (std::none_of(objects.begin(), objects.end(), [](const auto &object) { return !object->isHidden(); })) {
                if (stencil.rasterClip) bits &= ~masks.clearAfterMask;
                continue;
            }
            bits &= ~masks.clearBeforeMask;
            bits |= masks.maskObjectBit;
            if (stencil.write.isEnabled() && std::any_of(objects.begin(), objects.end(), [](const auto &object) {
                    return !object->isHidden() && (object->getMaskingObject() ||
                        std::dynamic_pointer_cast<MaskingObjectInterface>(object->getGraphicsObject()));
                })) bits |= stencil.write.writeMask;
            bits &= ~masks.clearAfterMask;
        }
        if (!canCache) {
            clearCache();
            return passes;
        }

        // Keep global render-pass ordering while sharing stencil within each index.
        std::map<int32_t, std::vector<std::shared_ptr<RenderPassInterface>>> passesByIndex;
        for (const auto &pass : passes) passesByIndex[pass->getRenderPassConfig().renderPassIndex].push_back(pass);
        for (auto it = caches.begin(); it != caches.end();) {
            if (passesByIndex.find(it->first) == passesByIndex.end()) {
                it->second.clear(map);
                it = caches.erase(it);
            } else {
                ++it;
            }
        }
        const bool invalidated = dirty.exchange(false);
        std::vector<std::shared_ptr<RenderPassInterface>> result;
        for (const auto &[index, indexPasses] : passesByIndex) {
            auto cachedPasses = caches[index].render(map, indexPasses, invalidated);
            result.insert(result.end(), cachedPasses.begin(), cachedPasses.end());
        }
        return result;
    }

    void pause() override {
        for (const auto &layer : layers) layer->pause();
        clearCache();
    }
    void resume() override { for (const auto &layer : layers) layer->resume(); invalidate(); }
    void hide() override { hidden = true; if (touchHandler) touchHandler->setEnabled(false); invalidate(); }
    void show() override { hidden = false; if (touchHandler) touchHandler->setEnabled(true); invalidate(); }
    void setAlpha(float value) override { for (const auto &layer : layers) layer->setAlpha(value); alpha = value; invalidate(); }
    float getAlpha() override { return alpha; }
    void setMaskingObject(const std::shared_ptr<MaskingObjectInterface> &mask) override {
        for (const auto &layer : layers) layer->setMaskingObject(mask);
        invalidate();
    }
    void setScissorRect(const std::optional<RectI> &rect) override {
        for (const auto &layer : layers) layer->setScissorRect(rect);
        invalidate();
    }
    LayerReadyState isReadyToRenderOffscreen() override {
        if (hidden) return LayerReadyState::READY;
        for (const auto &layer : layers) {
            auto state = layer->isReadyToRenderOffscreen();
            if (state != LayerReadyState::READY) return state;
        }
        return LayerReadyState::READY;
    }
    void enableAnimations(bool enabled) override { for (const auto &layer : layers) layer->enableAnimations(enabled); invalidate(); }
    void setErrorManager(const std::shared_ptr<ErrorManager> &manager) override { for (const auto &layer : layers) layer->setErrorManager(manager); }
    void forceReload() override { for (const auto &layer : layers) layer->forceReload(); invalidate(); }
    void setPrimaryRenderTarget(const std::shared_ptr<RenderTargetInterface> &value) override {
        for (const auto &layer : layers) layer->setPrimaryRenderTarget(value);
        invalidate();
    }
private:
    std::shared_ptr<MapInterface> attachedMap() {
        // Tile/animation invalidation can arrive while the render thread detaches the group.
        std::lock_guard<std::mutex> lock(attachmentMutex);
        return mapInterface.lock();
    }

    void clearCache() {
        auto map = attachedMap();
        for (auto &[index, cache] : caches) cache.clear(map);
        caches.clear();
        dirty = true;
    }

    const std::vector<std::shared_ptr<LayerInterface>> layers;
    const bool cached;
    std::vector<std::shared_ptr<ComputePassInterface>> computePasses;
    std::atomic<bool> dirty{true};
    std::atomic<bool> hidden{false};
    float alpha = 1.0f;
    std::mutex attachmentMutex;
    std::weak_ptr<MapInterface> mapInterface;
    std::shared_ptr<MapInterface> childMap;
    std::weak_ptr<TouchHandlerInterface> parentTouchHandler;
    std::shared_ptr<LayerGroupTouchHandler> touchHandler;
    std::map<int32_t, LayerRenderCache> caches;
};
}

std::shared_ptr<LayerGroupInterface> LayerGroupInterface::create(const std::vector<std::shared_ptr<LayerInterface>> &layers, bool cached) {
    return std::make_shared<LayerGroup>(layers, cached);
}
