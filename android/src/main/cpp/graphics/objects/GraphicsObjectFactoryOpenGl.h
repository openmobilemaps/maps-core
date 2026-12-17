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

#include "GraphicsObjectFactoryInterface.h"
#include "BaseShaderProgramOpenGl.h"

class GraphicsObjectFactoryOpenGl : public GraphicsObjectFactoryInterface {
public:
    bool supportsHardwareTessellation() override;
    bool supportsTextureDecoding() override;

    // Android API 30+ decodes natively. Other platforms and older api levels return nullptr.
    std::shared_ptr<TextureHolderInterface> decodeTexture(const ::djinni::DataRef &data, bool retainCpuPixels) override;

    std::shared_ptr<MutableTextureHolderInterface> createMutableTextureHolder(const ::djinni::DataRef &rgbaBytes, int32_t width, int32_t height) override;

    std::shared_ptr<Quad2dInterface> createQuad(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<TexturedPolygonInterface> createTexturedPolygon(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<Quad2dInterface> createQuadTessellated(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<Quad2dInterface> createQuadTessellatedDisplaced(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<Polygon2dInterface> createPolygon(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<Polygon2dInterface> createPolygonTessellated(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<LineGroup2dInterface> createLineGroup(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<PolygonGroup2dInterface> createPolygonGroup(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<PolygonExtrusionPatternGroup2dInterface> createPolygonExtrusionPatternGroup(const std::shared_ptr<ShaderProgramInterface> &shader) override;

    std::shared_ptr<PolygonPatternGroup2dInterface> createPolygonPatternGroup(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<Quad2dInterface> createQuadMask(bool is3D) override;

    std::shared_ptr<Polygon2dInterface> createPolygonMask(bool is3D) override;

    std::shared_ptr<Polygon2dInterface> createPolygonMaskTessellated(bool is3D) override;

    std::shared_ptr<TextInterface> createText(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<TextInstancedInterface> createTextInstanced(const std::shared_ptr<::ShaderProgramInterface> & shader) override;

    std::shared_ptr<Quad2dInstancedInterface> createQuadInstanced(const std::shared_ptr< ::ShaderProgramInterface> &shader) override;

    std::shared_ptr<Quad2dStretchedInstancedInterface> createQuadStretchedInstanced(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<IcosahedronInterface> createIcosahedronObject(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<TriangleMeshInterface> createTriangleMesh(const std::shared_ptr<::ShaderProgramInterface> &shader) override;

    std::shared_ptr<RenderTargetCompositeInterface> createRenderTargetComposite() override;

private:
    static std::shared_ptr<BaseShaderProgramOpenGl> enforceGlShader(const std::shared_ptr<::ShaderProgramInterface> &shader);
};
