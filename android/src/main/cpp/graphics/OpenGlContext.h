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

#include <array>
#include <atomic>
#include "OpenGlRenderingContextInterface.h"
#include "OpenGlRenderTargetInterface.h"
#include "LogarithmicDepthSettings.h"
#include "RenderingContextInterface.h"
#include "RenderingCullMode.h"
#include "TerrainShaderStateOpenGl.h"
#include <chrono>
#include <opengl_wrapper.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class OpenGlContext
        : public RenderingContextInterface,
          public OpenGlRenderingContextInterface,
          public std::enable_shared_from_this<OpenGlContext> {
public:
    OpenGlContext();

    // RenderingContextInterface

    virtual void onSurfaceCreated() override;

    virtual void setViewportSize(const ::Vec2I &size) override;

    virtual ::Vec2I getViewportSize() override;

    virtual void setBackgroundColor(const ::Color &color) override;

    void setCulling(RenderingCullMode mode) override;

    virtual void setupDrawFrame(int64_t vpMatrix, const ::Vec3D & origin, double screenPixelAsRealMeterFactor,
                                const ::LogarithmicDepthSettings &logarithmicDepthSettings) override;

    bool setDepthTestTarget(const std::shared_ptr<RenderTargetInterface> &target) override;
    GLuint getExternalDepthTexture() const { return externalDepthTexture; }
    virtual void prepareDepthTexture() override;

    virtual ::djinni::DataRef getDepthSnapshotData() override;

    virtual ::Vec2I getDepthSnapshotSize() override;

    virtual void preRenderStencilMask() override;

    virtual void postRenderStencilMask() override;

    virtual void clearStencilMask(int32_t clearMask) override;

    virtual void setupStencilWriteMask(int32_t writeMask, int32_t reference) override;

    virtual void applyScissorRect(const std::optional<::RectI> &scissorRect) override;

    virtual /*not-null*/ std::shared_ptr<RenderTargetInterface> getCreateOffscreenRenderTarget(const std::string &name) override;

    virtual void deleteOffscreenRenderTarget(const std::string &name) override;

    virtual std::vector</*not-null*/ std::shared_ptr<RenderTargetInterface>> getOffscreenRenderTargets() override;

    // A fixed-size RG32F or RG16F target with native linear filtering; null when
    // the driver cannot render to float textures, leaving draped objects on the sphere.
    virtual /*nullable*/ std::shared_ptr<RenderTargetInterface> getCreateTerrainHeightFieldTarget(const std::string &name,
                                                                                                  const ::Vec2I &size) override;
    virtual void setTerrainHeightField(const std::vector</*not-null*/ std::shared_ptr<TextureHolderInterface>> &textures,
                                       const std::vector<::RectD> &windows, float maximumHeight) override;
    // Binds the height field levels and windows plus the object's displacement to a draped program
    // (see BaseShaderProgramOpenGl::TERRAIN_FIELD_DEFINITION). Call with the program in use.
    void bindTerrainField(GLuint program, bool displacementEnabled, float heightOffset);

    // Negative means the displacement is unknown, so patch culling must be disabled.
    float terrainDisplacementBound(bool enabled, float heightOffset) const;

    const TerrainMeshLocationsOpenGl &getTerrainMeshLocations(GLuint program) { return terrainShaderState.meshLocations(program); }

    bool hasTerrainHeightField() const { return !terrainFieldTextures.empty() && !terrainFieldWindows.empty(); }

    virtual std::shared_ptr<OpenGlRenderingContextInterface> asOpenGlRenderingContext() override;

    // GlRenderingContextInterface

    virtual void resume() override;

    virtual void pause() override;

    virtual /*not-null*/ std::shared_ptr<OpenGlRenderTargetInterface>
    getCreateRenderTarget(const std::string &name, ::TextureFilterType textureFilter, const ::Color &clearColor, bool usesDepthStencil) override;

    virtual void deleteRenderTarget(const std::string &name) override;

    virtual std::vector</*not-null*/ std::shared_ptr<OpenGlRenderTargetInterface>> getRenderTargets() override;

    int getProgram(const std::string &name) override;

    void storeProgram(const std::string &name, int program) override;

    virtual float getAspectRatio() override;

    virtual int64_t getDeltaTimeMs() override;

    // OpenGlContext

    void cleanAll();

    uint64_t getProgramGeneration() const { return programGeneration; }
    uint64_t getGeometryGeneration() const { return geometryGeneration; }
    void deferGeometryBufferDeletion(GLuint vertices, GLuint indices, uint64_t generation);
    void deleteUnusedGeometryBuffers();

    // Binds the generated quad topology to the currently bound VAO.
    GLsizei bindQuadIndexBuffer(int32_t subdivision, GLuint &privateBuffer);

    GLuint getFrameUniformsBuffer(bool isScreenSpaceCoords);

    // Use this setter for blend equation changes to allow for clean blend-state deduplication
    void setBlendEquation(GLenum equation);
    // Use this setter for blend factor changes to allow for clean blend-state deduplication
    void setBlendFunc(GLenum source, GLenum destination);
    // Use this setter for factor changes to allow for clean blend-state deduplication
    void setBlendFuncSeparate(GLenum sourceRgb, GLenum destinationRgb, GLenum sourceAlpha, GLenum destinationAlpha);

    // Explicit pass role set by the bound render target. Specialized shaders may
    // opt into depth encoding; ordinary raster shaders do not inspect this state.
    void setPackedDepthPrepass(bool value) { packedDepthPrepass = value; }
    bool isPackedDepthPrepass() const { return packedDepthPrepass; }

    const LogarithmicDepthSettings &getLogarithmicDepthSettings() const { return logarithmicDepthSettings; }

protected:
    friend class OpenGlRenderTarget;
    // The host main framebuffer may be nonzero (for example, JVM multisampling).
    bool renderTargetBound = false;
    uint64_t mainFrameNumber = 0;
    GLuint externalDepthTexture = 0;
    uint64_t geometryGeneration = 0;
    std::mutex geometryDeletionMutex;
    std::vector<GLuint> unusedGeometryBuffers;
    std::array<GLuint, 7> quadIndexBuffers{};
    void packAndReadBackDepthSnapshot(GLuint sourceFramebuffer);

    RenderingCullMode cullMode = RenderingCullMode::NONE;
    std::atomic_flag backgroundColorValid = ATOMIC_FLAG_INIT;
    Color backgroundColor = Color(0, 0, 0, 1);

    std::unordered_map<std::string, int> programs;
    uint64_t programGeneration;
    std::mutex renderTargetMutex;
    std::unordered_map<std::string, std::shared_ptr<OpenGlRenderTargetInterface>> renderTargets;
    // Preserve producer-before-consumer order for targets registered in dependency order.
    std::vector<std::string> renderTargetOrder;
    // drawn before the other targets, which may already drape their content on the field
    std::unordered_set<std::string> terrainHeightFieldTargetNames;

    GLuint frameUniformsBuffer = GL_INVALID_INDEX;
    GLuint identityFrameUniformsBuffer = GL_INVALID_INDEX;
    std::optional<GLenum> cachedBlendEquation;
    std::optional<std::array<GLenum, 4>> cachedBlendFactors;

    // terrain height field, see bindTerrainField
    bool floatTargetsChecked = false;
    GLenum terrainHeightFieldFormat = GL_NONE;
    // Retain the holders, not their GL names: render targets recreate their textures on resume.
    std::vector<std::shared_ptr<TextureHolderInterface>> terrainFieldTextures;
    std::vector<std::array<float, 4>> terrainFieldWindows;
    float terrainFieldMaximumHeight = -1.0f;
    TerrainShaderStateOpenGl terrainShaderState;
    GLuint depthSnapshotTexture = 0;
    GLuint depthSnapshotFramebuffer = 0;
    Vec2I depthSnapshotSize = Vec2I(0, 0);
    bool depthSnapshotPrepared = false;
    bool depthSnapshotBlitFailed = false;
    // internal format of the snapshot texture; must match the source buffer for the depth blit,
    // 0 = not yet derived from the context's depth/stencil bits
    GLint depthSnapshotFormat = 0;

    // downsampled RGBA8-packed copy of the depth snapshot, read back to the CPU via alternating
    // PBOs (one frame of latency) and decoded on demand in getDepthSnapshotData
    GLuint depthPackProgram = 0;
    GLuint depthPackTexture = 0;
    GLuint depthPackFramebuffer = 0;
    Vec2I depthPackSize = Vec2I(0, 0);
    GLuint depthReadPbos[2] = {0, 0};
    Vec2I depthReadPboSizes[2] = {Vec2I(0, 0), Vec2I(0, 0)};
    int depthReadPboNewest = -1;

    Vec2I viewportSize = Vec2I(0, 0);

    std::chrono::milliseconds timeCreation;
    int64_t timeFrameDelta = 0;
    bool packedDepthPrepass = false;
    LogarithmicDepthSettings logarithmicDepthSettings = LogarithmicDepthSettings(false, 1.0, 2.0);
};
