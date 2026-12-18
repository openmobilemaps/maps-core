/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "GraphicsObjectFactoryOpenGl.h"
#include "TessellationSettings.h"
#include "ColorShaderOpenGl.h"
#include "LineGroup2dOpenGl.h"
#include "Polygon2dOpenGl.h"
#include "PolygonGroup2dOpenGl.h"
#include "PolygonPatternGroup2dOpenGl.h"
#include "PolygonExtrusionPatternGroup2dOpenGl.h"
#include "Quad2dInstancedOpenGl.h"
#include "Quad2dOpenGl.h"
#include "Quad2dTessellatedDisplacedOpenGl.h"
#include "TexturedPolygonOpenGl.h"
#include "Text2dOpenGl.h"
#include "Text2dInstancedOpenGl.h"
#include "Quad2dStretchedInstancedOpenGl.h"
#include "IcosahedronOpenGl.h"
#include "RenderTargetCompositeOpenGl.h"
#include "TriangleMeshOpenGl.h"
#include "RawTextureHolderOpenGl.h"

#if defined(__ANDROID__)

#include <android/bitmap.h>
#include <android/imagedecoder.h>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#endif

#if HARDWARE_TESSELLATION_SUPPORTED

#include "Quad2dTessellatedOpenGl.h"
#include "Polygon2dTessellatedOpenGl.h"
#include "TessellatedColorShaderOpenGl.h"

#endif

bool GraphicsObjectFactoryOpenGl::supportsHardwareTessellation() {
    return HARDWARE_TESSELLATION_SUPPORTED;
}

bool GraphicsObjectFactoryOpenGl::supportsTextureDecoding() {
#if defined(__ANDROID__)
    if (__builtin_available(android 30, *)) {
        return true;
    }
#endif
    return false;
}

std::shared_ptr<TextureHolderInterface> GraphicsObjectFactoryOpenGl::decodeTexture(const ::djinni::DataRef &data, bool retainCpuPixels) {
#if defined(__ANDROID__)

    if (__builtin_available(android 30, *)) {
        if (data.len() == 0) {
            return nullptr;
        }

        AImageDecoder *rawDecoder = nullptr;
        if (AImageDecoder_createFromBuffer(data.buf(), data.len(), &rawDecoder) != ANDROID_IMAGE_DECODER_SUCCESS) {
            return nullptr;
        }
        const std::unique_ptr<AImageDecoder, decltype(&AImageDecoder_delete)> decoder(rawDecoder, AImageDecoder_delete);
        if (AImageDecoder_setAndroidBitmapFormat(decoder.get(), ANDROID_BITMAP_FORMAT_RGBA_8888) != ANDROID_IMAGE_DECODER_SUCCESS
                || AImageDecoder_setUnpremultipliedRequired(decoder.get(), true) != ANDROID_IMAGE_DECODER_SUCCESS) {
            return nullptr;
        }

        const auto *header = AImageDecoder_getHeaderInfo(decoder.get());
        const int32_t width = AImageDecoderHeaderInfo_getWidth(header);
        const int32_t height = AImageDecoderHeaderInfo_getHeight(header);

        if (width <= 0 || height <= 0 || static_cast<size_t>(width) > std::numeric_limits<size_t>::max() / 4) {
            return nullptr;
        }
        const size_t stride = static_cast<size_t>(width) * 4;

        if (static_cast<size_t>(height) > std::numeric_limits<size_t>::max() / stride ||
            AImageDecoder_getMinimumStride(decoder.get()) > stride) {
            return nullptr;
        }
        std::vector<uint8_t> pixels(stride * static_cast<size_t>(height));

        if (AImageDecoder_decodeImage(decoder.get(), pixels.data(), stride, pixels.size()) != ANDROID_IMAGE_DECODER_SUCCESS) {
            return nullptr;
        }

        return std::make_shared<RawTextureHolderOpenGl>(::djinni::DataRef(std::move(pixels)), width, height);
    }

#endif
    return nullptr;
}

std::shared_ptr<MutableTextureHolderInterface> GraphicsObjectFactoryOpenGl::createMutableTextureHolder(
        const ::djinni::DataRef &rgbaBytes, int32_t width, int32_t height) {
    return std::make_shared<RawTextureHolderOpenGl>(rgbaBytes, width, height);
}

std::shared_ptr<Quad2dInterface> GraphicsObjectFactoryOpenGl::createQuad(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<Quad2dOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<TexturedPolygonInterface>
GraphicsObjectFactoryOpenGl::createTexturedPolygon(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<TexturedPolygonOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<Quad2dInterface> GraphicsObjectFactoryOpenGl::createQuadTessellated(const std::shared_ptr<::ShaderProgramInterface> &shader) {
#if HARDWARE_TESSELLATION_SUPPORTED
    return std::make_shared<Quad2dTessellatedOpenGl>(enforceGlShader(shader));
#else
    return nullptr;
#endif

}

std::shared_ptr<Quad2dInterface> GraphicsObjectFactoryOpenGl::createQuadTessellatedDisplaced(const std::shared_ptr<::ShaderProgramInterface> &shader) {
#if HARDWARE_TESSELLATION_SUPPORTED
    return std::make_shared<Quad2dTessellatedDisplacedOpenGl>(enforceGlShader(shader));
#else
    return nullptr;
#endif
}

std::shared_ptr<Polygon2dInterface>
GraphicsObjectFactoryOpenGl::createPolygon(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<Polygon2dOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<Polygon2dInterface>
GraphicsObjectFactoryOpenGl::createPolygonTessellated(const std::shared_ptr<::ShaderProgramInterface> &shader) {
#if HARDWARE_TESSELLATION_SUPPORTED
    return std::make_shared<Polygon2dTessellatedOpenGl>(enforceGlShader(shader));
#else
    return nullptr;
#endif
}

std::shared_ptr<LineGroup2dInterface>
GraphicsObjectFactoryOpenGl::createLineGroup(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<LineGroup2dOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<PolygonGroup2dInterface>
GraphicsObjectFactoryOpenGl::createPolygonGroup(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<PolygonGroup2dOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<PolygonExtrusionPatternGroup2dInterface>
GraphicsObjectFactoryOpenGl::createPolygonExtrusionPatternGroup(const std::shared_ptr<ShaderProgramInterface> &shader) {
    return std::make_shared<PolygonExtrusionPatternGroup2dOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<PolygonPatternGroup2dInterface>
GraphicsObjectFactoryOpenGl::createPolygonPatternGroup(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<PolygonPatternGroup2dOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<Quad2dInterface> GraphicsObjectFactoryOpenGl::createQuadMask(bool is3D) {
    return std::make_shared<Quad2dOpenGl>(std::make_shared<ColorShaderOpenGl>(is3D));
}

std::shared_ptr<Polygon2dInterface> GraphicsObjectFactoryOpenGl::createPolygonMask(bool is3D) {
    auto shader = std::make_shared<ColorShaderOpenGl>(is3D, false);
    shader->setColor(1, 1, 1, 1);
    return std::make_shared<Polygon2dOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<Polygon2dInterface> GraphicsObjectFactoryOpenGl::createPolygonMaskTessellated(bool is3D) {
#if HARDWARE_TESSELLATION_SUPPORTED
    auto shader = std::make_shared<TessellatedColorShaderOpenGl>(is3D, false, false);
    shader->setColor(1, 1, 1, 1);
    return std::make_shared<Polygon2dTessellatedOpenGl>(enforceGlShader(shader));
#else
    return nullptr;
#endif
}

std::shared_ptr<TextInterface> GraphicsObjectFactoryOpenGl::createText(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<Text2dOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<TextInstancedInterface> GraphicsObjectFactoryOpenGl::createTextInstanced(const std::shared_ptr<::ShaderProgramInterface> & shader) {
    return std::make_shared<Text2dInstancedOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<Quad2dInstancedInterface> GraphicsObjectFactoryOpenGl::createQuadInstanced(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<Quad2dInstancedOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<Quad2dStretchedInstancedInterface>
GraphicsObjectFactoryOpenGl::createQuadStretchedInstanced(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<Quad2dStretchedInstancedOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<IcosahedronInterface>
GraphicsObjectFactoryOpenGl::createIcosahedronObject(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<IcosahedronOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<TriangleMeshInterface>
GraphicsObjectFactoryOpenGl::createTriangleMesh(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    return std::make_shared<TriangleMeshOpenGl>(enforceGlShader(shader));
}

std::shared_ptr<RenderTargetCompositeInterface> GraphicsObjectFactoryOpenGl::createRenderTargetComposite() {
    return std::make_shared<RenderTargetCompositeOpenGl>();
}

std::shared_ptr<BaseShaderProgramOpenGl> GraphicsObjectFactoryOpenGl::enforceGlShader(const std::shared_ptr<::ShaderProgramInterface> &shader) {
    std::shared_ptr<BaseShaderProgramOpenGl> glShader = std::dynamic_pointer_cast<BaseShaderProgramOpenGl>(shader);
    if (!glShader) {
        throw std::runtime_error("GraphicsObjectFactoryOpenGl: ShaderProgramInterface doesn't extend BaseShaderProgramOpenGl!");
    }
    return glShader;
}
