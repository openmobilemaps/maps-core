#pragma once

#include <atomic>
#include "Tiled2dMapVectorSymbolGroup.h"
#include "FeatureStateTransition.h"

// One feature's geometry, independent of the source tile's lifetime.
struct Tiled2dMapVectorSymbolState {
    struct Appearance {
        std::shared_ptr<Tiled2dMapVectorStateManager> state;
        std::shared_ptr<SymbolVectorLayerDescription> style;
        Actor<Tiled2dMapVectorSymbolGroup> group;
        std::shared_ptr<std::atomic<SymbolPreparationState>> preparation =
            std::make_shared<std::atomic<SymbolPreparationState>>(SymbolPreparationState::Loading);
        std::vector<std::shared_ptr<Tiled2dMapVectorSymbolObject>> objects;
        size_t spriteCount = 0;
        double weight = 0;
        double startWeight = 0;
        bool setup = false;
    };
    std::shared_ptr<SymbolVectorLayerDescription> style;
    std::shared_ptr<FeatureContext> feature;
    Tiled2dMapVersionedTileInfo tile;
    int32_t layerIndex;
    std::shared_ptr<std::vector<Tiled2dMapVectorTileInfo::FeatureTuple>> features;
    std::shared_ptr<Tiled2dMapVectorStateManager> originalState;
    std::shared_ptr<Tiled2dMapVectorStateManager> requestedState;
    std::vector<std::shared_ptr<Appearance>> appearances;
    // Target is the current destination. Pending replaces it only after preparation succeeds;
    // outgoing appearances remain in the list until their weights reach zero.
    std::shared_ptr<Appearance> target;
    std::shared_ptr<Appearance> pending;
    std::shared_ptr<FeatureStateTransition> values = std::make_shared<FeatureStateTransition>();
    std::unique_ptr<SymbolAnimationCoordinator> transition;
    bool needsRebuild = false;
    bool active = false;
    bool sourceVisible = false;
    std::vector<std::shared_ptr<RenderObjectInterface>> renderObjects;

    Tiled2dMapVectorSymbolState(std::shared_ptr<SymbolVectorLayerDescription> style,
                              const Tiled2dMapVersionedTileInfo &tile,
                              const Tiled2dMapVectorTileInfo::FeatureTuple &feature, int32_t layerIndex,
                              std::shared_ptr<Tiled2dMapVectorStateManager> state)
        : style(std::move(style)), feature(std::get<0>(feature)), tile(tile), layerIndex(layerIndex),
          features(std::make_shared<std::vector<Tiled2dMapVectorTileInfo::FeatureTuple>>()), originalState(std::move(state)) {
        features->push_back(feature);
    }

    std::optional<Tiled2dMapVersionedTileInfo> originalTile() const {
        // Point features can appear in several neighboring/parent tiles; line geometry is tile-clipped.
        return feature->geomType == vtzero::GeomType::POINT ? std::nullopt : std::optional<Tiled2dMapVersionedTileInfo>(tile);
    }

    bool hasSameFeatureData(const Tiled2dMapVectorTileInfo::FeatureTuple &other) const {
        if (features->front() == other) return true;
        const auto &[context, geometry] = other;
        return feature->geomType == context->geomType && feature->propertiesMap == context->propertiesMap &&
               std::get<1>(features->front())->getPointCoordinates() == geometry->getPointCoordinates();
    }
};
