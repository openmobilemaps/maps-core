/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "SimpleLayerInterface.h"
#include "TriangleMeshLayerInterface.h"
#include "TriangleMeshDescription.h"
#include "TriangleMeshInterface.h"
#include "MeshLitShaderInterface.h"
#include "MeshShadingParameters.h"
#include "MapInterface.h"
#include "RenderObject.h"
#include "RenderPass.h"
#include "TriangleMeshParser.h"
#include "TextureHolderInterface.h"
#include "TriangleMeshTextureKind.h"
#include "RenderTargetCompositeInterface.h"
#include "RenderTargetInterface.h"
#include "MapCamera3d.h"
#include "DataRef.hpp"
#include <chrono>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

class TriangleMeshLayer : public TriangleMeshLayerInterface,
                          public SimpleLayerInterface,
                          public std::enable_shared_from_this<TriangleMeshLayer> {
  public:
    explicit TriangleMeshLayer(const std::shared_ptr<LoaderInterface> &loader);

    void add(const TriangleMeshDescription &description) override;
    void addFromData(const TriangleMeshDescription &description, const ::djinni::DataRef &data) override;
    void remove(const std::string &identifier) override;
    void clear() override;
    void setVertices(const std::string &identifier, const SharedBytes &vertices, const SharedBytes &indices,
                     const Vec3D &origin) override;
    void setTexture(const std::string &identifier, const std::shared_ptr<TextureHolderInterface> &texture) override;
    void setTextureMap(const std::string &identifier, TriangleMeshTextureKind kind,
                       const std::shared_ptr<TextureHolderInterface> &texture) override;
    void setSunPosition(const Vec3D &direction) override;
    void setColor(const std::string &identifier, const Color &color) override;
    void setShadingParameters(const std::string &identifier, const MeshShadingParameters &parameters) override;
    MeshShadingParameters getShadingParameters(const std::string &identifier) override;
    void setScaleMultiplier(const std::string &identifier, double scaleMultiplier) override;
    void setCameraFollow(const std::string &identifier, bool enabled, double forwardOffsetMeters, double rightOffsetMeters,
                         double verticalOffsetMeters, double yawDegrees, double pitchDegrees, double rollDegrees,
                         double metersPerUnit) override;
    void setLocalSpin(const std::string &identifier, bool enabled, const ::Vec3D &origin, const ::Vec3D &axis,
                      const ::Vec3D &aabbMin, const ::Vec3D &aabbMax, double degreesPerSecond) override;
    std::shared_ptr<LayerInterface> asLayerInterface() override;

    void onAdded(const std::shared_ptr<MapInterface> &mapInterface, int32_t layerIndex) override;
    void onRemoved() override;
    void update() override;
    std::vector<std::shared_ptr<RenderPassInterface>> buildRenderPasses() override;
    void pause() override;
    void resume() override;
    void hide() override;
    void show() override;
    void setAlpha(float alpha) override;
    float getAlpha() override;
    LayerReadyState isReadyToRenderOffscreen() override;

  private:
    struct LocalGpuMesh {
        std::vector<float> vertices;
        std::vector<uint32_t> indices;
    };

    struct Entry {
        TriangleMeshDescription description;
        std::shared_ptr<TriangleMeshInterface> mesh;
        std::shared_ptr<MeshLitShaderInterface> shader;
        std::shared_ptr<RenderObject> renderObject;
        std::shared_ptr<LocalGpuMesh> localMesh;
        Vec3D localBoundsMin{0.0, 0.0, 0.0};
        Vec3D localBoundsMax{0.0, 0.0, 0.0};
        Vec3D plantedOrigin{0.0, 0.0, 0.0};
        bool hasLocalBounds = false;
        bool hasPlantedOrigin = false;
        bool cameraFollow = false;
        double followForwardMeters = 0.0;
        double followRightMeters = 0.0;
        double followVerticalMeters = 0.0;
        double followYawDegrees = 0.0;
        double followPitchDegrees = 0.0;
        double followRollDegrees = 0.0;
        double followMetersPerUnit = 0.0;
        bool spinEnabled = false;
        Vec3D spinOrigin{0.0, 0.0, 0.0};
        Vec3D spinAxis{0.0, 0.0, 1.0};
        Vec3D spinAabbMin{0.0, 0.0, 0.0};
        Vec3D spinAabbMax{0.0, 0.0, 0.0};
        double spinDegreesPerSecond = 0.0;
        double spinAngleDegrees = 0.0;
        std::vector<size_t> spinVertexIndices;
        std::vector<float> plantedVertices;
        Vec3D modelBoundsMin{0.0, 0.0, 0.0};
        Vec3D modelBoundsMax{0.0, 0.0, 0.0};
        bool hasModelBounds = false;
        bool modelSpaceOnGpu = false;
        bool directVertices = false;
        double scaleMultiplier = 1.0;
    };

    struct PendingAdd {
        TriangleMeshDescription description;
        std::optional<std::vector<uint8_t>> data;
    };

    struct PendingSpin {
        bool enabled = false;
        Vec3D origin{0.0, 0.0, 0.0};
        Vec3D axis{0.0, 0.0, 1.0};
        Vec3D aabbMin{0.0, 0.0, 0.0};
        Vec3D aabbMax{0.0, 0.0, 0.0};
        double degreesPerSecond = 0.0;
    };

    void addOrQueue(const TriangleMeshDescription &description, bool loadUrl);
    void ensureGraphics(Entry &entry);
    void loadFromUrl(const TriangleMeshDescription &description);
    void ingestMeshBytes(const TriangleMeshDescription &description, const uint8_t *buf, size_t len);
    void applyParsedMesh(const TriangleMeshDescription &description, const TriangleMeshData &mesh);
    void plantGrounded(Entry &entry, bool requestSetup, bool shouldInvalidate);
    void plantGroundedWithScaleMultiplier(Entry &entry, bool requestSetup, bool shouldInvalidate);
    void plantFollowWithAxes(Entry &entry, const Vec3D &right, const Vec3D &up, const Vec3D &forward, const Vec3D &eyeWorld,
                             bool requestSetup, bool shouldInvalidate);
    const std::vector<float> &spunLocalVertices(Entry &entry, std::vector<float> &storage);
    void applySpinConfig(Entry &entry, const PendingSpin &spin);
    void refreshSpinVertexIndices(Entry &entry);
    void uploadPlanted(Entry &entry, std::vector<float> &vertices, const std::vector<uint32_t> &indices, const Vec3D &origin,
                       bool requestSetup, bool shouldInvalidate);
    static std::shared_ptr<LocalGpuMesh> buildLocalGpuMesh(const TriangleMeshData &mesh);
    bool isMeshVisible(const Entry &entry) const;
    void generateRenderPasses();
    void setupMesh(const std::shared_ptr<TriangleMeshInterface> &mesh);
    void applyTexture(const std::shared_ptr<TriangleMeshInterface> &mesh, TriangleMeshTextureKind kind,
                      const std::shared_ptr<TextureHolderInterface> &texture);
    void ensureOffscreenGraphics();
    void updateLocalVpMatrix();
    void teardownOffscreenGraphics();

    static constexpr const char *kOffscreenTargetName = "triangle_mesh";
    static constexpr const char *kOffscreenDepthTargetName = "triangle_mesh_depth";
    static constexpr float kLocalClipMarginMeters = 5.0f;
    static constexpr int32_t kOffscreenColorPassIndex = 0;
    static constexpr int32_t kOffscreenMainDepthPassIndex = 1;
    static constexpr int32_t kCompositePassIndex = 100;

    const std::shared_ptr<LoaderInterface> loader;
    std::shared_ptr<MapInterface> mapInterface;
    std::recursive_mutex mutex;
    std::vector<PendingAdd> addingQueue;
    std::unordered_map<std::string, Entry> entries;
    std::unordered_map<std::string, std::unordered_map<TriangleMeshTextureKind, std::shared_ptr<TextureHolderInterface>>>
        pendingTextures;
    std::unordered_map<std::string, PendingSpin> pendingSpins;
    std::unordered_map<std::string, double> pendingScales;
    std::unordered_map<std::string, MeshShadingParameters> shadingParametersByIdentifier;
    std::vector<std::shared_ptr<RenderPassInterface>> renderPasses;
    std::shared_ptr<RenderTargetInterface> offscreenTarget;
    std::shared_ptr<RenderTargetInterface> offscreenDepthTarget;
    std::shared_ptr<RenderTargetCompositeInterface> composite;
    std::shared_ptr<RenderObject> compositeRenderObject;
    std::shared_ptr<std::vector<float>> localVpMatrix = std::make_shared<std::vector<float>>(16, 0.0f);
    bool offscreenRenderingEnabled = false;
    bool hidden = false;
    float alpha = 1.0f;
    Vec3D sunPosition = Vec3D(0.7, 0.4, 0.35);
    std::optional<std::chrono::steady_clock::time_point> lastSpinTime;
};
