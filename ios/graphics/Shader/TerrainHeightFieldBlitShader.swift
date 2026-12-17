/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

import Foundation
import MapCoreSharedModule
@preconcurrency import Metal
import simd

/// Writes decoded raster-dem heights into the shared terrain height field (see
/// `TerrainHeightField` in the shared module). The field target has float height
/// and coverage channels, so this shader builds its own pipeline instead of using the pipeline library,
/// whose pipelines are bound to the color pixel format.
final class TerrainHeightFieldBlitShader: BaseShader, @unchecked Sendable {
    // Full float heights: rg16Float quantizes them to 1-4 m in mountains, which shows as terraces.
    static let colorPixelFormat: MTLPixelFormat = .rg32Float

    /// Older GPUs cannot filter rg32Float, so the terrain field is filtered in the shader there
    /// (see terrainFieldReadBilinear in DataStructures.metal).
    static let usesManualFiltering: Bool = {
        if #available(macOS 11.0, iOS 14.0, tvOS 16.0, *) {
            return !MetalContext.current.device.supports32BitFloatFiltering
        }
        return true
    }()

    private struct Params {
        var window: SIMD4<Float>
        var decode: SIMD4<Float>
    }

    private var params = Params(window: SIMD4<Float>(0, 0, 1, -1), decode: SIMD4<Float>(1, 0, 0, 0))
    private var buffer: MTLBuffer

    init() {
        guard let buffer = MetalContext.current.device.makeBuffer(length: MemoryLayout<Params>.stride, options: []) else {
            fatalError("Could not create buffer")
        }
        self.buffer = buffer
        // the vertex layout and model-matrix usage of a textured quad; the pipeline itself is custom
        super.init(shader: .alphaShader)
        upload()
    }

    override func setupProgram(_: MCRenderingContextInterface?) {
        if pipeline == nil {
            pipeline = Self.makePipeline()
        }
    }

    override func preRender(encoder: MTLRenderCommandEncoder, context: RenderingContext) {
        guard let pipeline = activePipeline else { return }
        context.setRenderPipelineStateIfNeeded(pipeline)
        encoder.setVertexBuffer(buffer, offset: 0, index: 4)
        encoder.setFragmentBuffer(buffer, offset: 0, index: 1)
    }

    private func upload() {
        // A fresh buffer per change: the previous frame's blit pass may still read the old one on the
        // GPU, and the window it samples must match the level windows bound for that frame.
        var params = self.params
        if let fresh = MetalContext.current.device.makeBuffer(bytes: &params, length: MemoryLayout<Params>.stride, options: []) {
            buffer = fresh
        } else {
            buffer.contents().copyMemory(from: &params, byteCount: MemoryLayout<Params>.stride)
        }
    }

    private static func makePipeline() -> MTLRenderPipelineState? {
        let context = MetalContext.current
        let descriptor = MTLRenderPipelineDescriptor()
        descriptor.label = "Terrain height field blit"
        descriptor.vertexDescriptor = Vertex3DTexture.descriptor
        descriptor.vertexFunction = context.library.makeFunction(name: "terrainHeightFieldBlitVertexShader")
        descriptor.fragmentFunction = context.library.makeFunction(name: "terrainHeightFieldBlitFragmentShader")
        descriptor.colorAttachments[0].pixelFormat = colorPixelFormat
        descriptor.colorAttachments[0].isBlendingEnabled = false
        descriptor.depthAttachmentPixelFormat = MetalContext.depthPixelFormat
        descriptor.stencilAttachmentPixelFormat = MetalContext.depthPixelFormat
        do {
            return try context.device.makeRenderPipelineState(descriptor: descriptor)
        } catch {
            assertionFailure("Terrain height field blit pipeline: \(error)")
            return nil
        }
    }
}

extension TerrainHeightFieldBlitShader: MCTerrainHeightFieldBlitShaderInterface {
    func setWindow(_ window: MCRectD) {
        params.window = SIMD4<Float>(Float(window.x), Float(window.y), Float(window.width), Float(window.height))
        upload()
    }

    func setDecode(_ decodeFactors: MCVec3F, decodeBaseShift: Float) {
        params.decode = SIMD4<Float>(decodeFactors.x, decodeFactors.y, decodeFactors.z, decodeBaseShift)
        upload()
    }

    func asShaderProgram() -> (any MCShaderProgramInterface)? {
        self
    }
}
