#pragma once

#include "MapInterface.h"
#include "Quad2dInterface.h"
#include "RenderTargetInterface.h"
#include "RenderPassInterface.h"
#include "Vec2I.h"
#include "Vec3D.h"

// Render-thread-only owner of one render-pass index's retained image and composition quad.
// LayerGroup owns invalidation; this class owns GPU resources and camera compatibility.
class LayerRenderCache final {
public:
    LayerRenderCache();
    std::vector<std::shared_ptr<RenderPassInterface>> render(
        const std::shared_ptr<MapInterface> &map,
        const std::vector<std::shared_ptr<RenderPassInterface>> &passes, bool invalidated);
    void clear(const std::shared_ptr<MapInterface> &map);

private:
    const std::string targetName;
    std::shared_ptr<RenderTargetInterface> target;
    std::shared_ptr<Quad2dInterface> quad;
    std::vector<float> lastMatrix;
    Vec3D lastOrigin{0, 0, 0};
    Vec2I lastSize{0, 0};
    double lastScale = 0;
};
