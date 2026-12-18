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

/// Indexed triangle list: interleaved float4 position, float4 normal and float4 material color, with uint32 indices.
final class TriangleMesh: BaseGraphicsObject, @unchecked Sendable {
    /// Matches TriangleMeshLayer::kOffscreenMainDepthPassIndex.
    private static let offscreenMainDepthPassIndex: Int32 = 1

    private var shader: MCShaderProgramInterface
    private var verticesBuffer: MTLBuffer?
    private var indicesBuffer: MTLBuffer?
    private var vertexBufferSlots: [MTLBuffer?] = Array(repeating: nil, count: RenderingContext.bufferCount)
    private var indexBufferSlots: [MTLBuffer?] = Array(repeating: nil, count: RenderingContext.bufferCount)
    private var bufferSlot = 0
    private var indicesCount: Int = 0
    private var depthOnlyPipeline: MTLRenderPipelineState?
    private var textures: [MTLTexture?] = Array(repeating: nil, count: 2)

    private static func makeSolidTexture(r: UInt8, g: UInt8, b: UInt8, a: UInt8 = 255) -> MTLTexture {
        let descriptor = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: 1, height: 1, mipmapped: false)
        descriptor.usage = .shaderRead
        descriptor.storageMode = .shared
        guard let texture = MetalContext.current.device.makeTexture(descriptor: descriptor) else {
            fatalError("TriangleMesh fallback texture")
        }
        var px: [UInt8] = [r, g, b, a]
        px.withUnsafeBytes { raw in
            texture.replace(region: MTLRegionMake2D(0, 0, 1, 1), mipmapLevel: 0, withBytes: raw.baseAddress!, bytesPerRow: 4)
        }
        return texture
    }

    private static let fallbackTextures: [MTLTexture] = [
        makeSolidTexture(r: 255, g: 255, b: 255),
        makeSolidTexture(r: 128, g: 128, b: 255),
    ]

    init(shader: MCShaderProgramInterface, metalContext: MetalContext, label: String = "TriangleMesh") {
        self.shader = shader
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(Sampler.magLinear.rawValue)!,
                label: label)
    }

    override func render(
        encoder: MTLRenderCommandEncoder,
        context: RenderingContext,
        renderPass pass: MCRenderPassConfig,
        vpMatrix: Int64,
        mMatrix: Int64,
        origin: MCVec3D,
        isMasked: Bool,
        screenPixelAsRealMeterFactor _: Double,
        isScreenSpaceCoords: Bool
    ) {
        lock.lock()
        defer { lock.unlock() }

        guard let verticesBuffer, let indicesBuffer else { return }

        #if DEBUG
            encoder.pushDebugGroup(label)
            defer { encoder.popDebugGroup() }
        #endif

        let isOffscreen = pass.renderTarget != nil
        let isMainDepthOffscreenPass = isOffscreen && pass.renderPassIndex == Self.offscreenMainDepthPassIndex

        if isMasked {
            encoder.setDepthStencilState(maskDepthStencilState(for: pass))
            encoder.setStencilReferenceValue(maskStencilReference(for: pass))
        } else {
            encoder.setDepthStencilState(context.defaultMaskDepth)
        }

        if isMainDepthOffscreenPass {
            if let meshLit = shader as? MeshLitShader {
                meshLit.preRender(encoder: encoder, context: context)
            } else {
                shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)
            }
            ensureDepthOnlyPipeline()
            if let depthOnlyPipeline {
                context.setRenderPipelineStateIfNeeded(depthOnlyPipeline)
            }
        } else {
            shader.setupProgram(context)
            shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)
        }

        encoder.setVertexBuffer(verticesBuffer, offset: 0, index: 0)

        if let vpMatrixPointer = UnsafeRawPointer(bitPattern: Int(vpMatrix)) {
            encoder.setVertexBytes(vpMatrixPointer, length: 64, index: MetalBufferIndex.globalVpMatrix)
        }

        if shader.usesModelMatrix() {
            if let mMatrixPointer = UnsafeRawPointer(bitPattern: Int(mMatrix)) {
                encoder.setVertexBytes(mMatrixPointer, length: 64, index: 2)
            }
        }

        setOriginOffsetBytes(encoder: encoder, origin: origin, index: 3)

        encoder.setFragmentSamplerState(sampler, index: 0)
        for slot in 0..<2 {
            encoder.setFragmentTexture(textures[slot] ?? Self.fallbackTextures[slot], index: slot)
        }

        if isOffscreen && !isMainDepthOffscreenPass {
            encoder.setDepthBias(-1.0, slopeScale: -1.0, clamp: -2.0)
        } else if !isOffscreen {
            encoder.setDepthBias(-2.0, slopeScale: -2.0, clamp: -4.0)
        }

        // Metal winding is inverted vs OpenGL; .front matches GL back-face cull.
        encoder.setCullMode(.front)
        encoder.drawIndexedPrimitives(
            type: .triangle,
            indexCount: indicesCount,
            indexType: .uint32,
            indexBuffer: indicesBuffer,
            indexBufferOffset: 0)

        encoder.setDepthBias(0.0, slopeScale: 0.0, clamp: 0.0)

        if let cullMode = context.cullMode {
            switch cullMode {
                case .BACK: encoder.setCullMode(.front)
                case .FRONT: encoder.setCullMode(.back)
                case .NONE: encoder.setCullMode(.none)
                @unknown default: encoder.setCullMode(.none)
            }
        }
    }

    private func ensureDepthOnlyPipeline() {
        guard depthOnlyPipeline == nil else { return }
        let library = MetalContext.current.library
        let descriptor = PipelineDescriptorFactory.pipelineDescriptor(
            vertexDescriptor: PipelineType.meshLitShader.vertexDescriptor,
            label: "TriangleMesh depth-only",
            vertexShader: PipelineType.meshLitShader.vertexShader,
            fragmentShader: PipelineType.meshLitShader.fragmentShader,
            blendMode: .NORMAL,
            device: device,
            library: library,
            colorWriteMask: .none
        )
        depthOnlyPipeline = try? device.makeRenderPipelineState(descriptor: descriptor)
    }
}

extension TriangleMesh: MCTriangleMeshInterface {
    func setVertices(_ vertices: MCSharedBytes, indices: MCSharedBytes, origin: MCVec3D) {
        guard vertices.elementCount > 0, indices.elementCount > 0,
            let vertexPointer = UnsafeRawPointer(bitPattern: Int(vertices.address)),
            let indexPointer = UnsafeRawPointer(bitPattern: Int(indices.address))
        else {
            lock.withCritical {
                indicesCount = 0
                verticesBuffer = nil
                indicesBuffer = nil
                originOffset = origin
            }
            return
        }

        let vertexLength = Int(vertices.elementCount * vertices.bytesPerElement)
        let indexLength = Int(indices.elementCount * indices.bytesPerElement)

        lock.lock()
        bufferSlot = (bufferSlot + 1) % RenderingContext.bufferCount
        let slot = bufferSlot
        let existingVertices = vertexBufferSlots[slot]
        let existingIndices = indexBufferSlots[slot]
        lock.unlock()

        let nextVertices: MTLBuffer?
        if let existing = existingVertices, existing.length >= vertexLength {
            existing.contents().copyMemory(from: vertexPointer, byteCount: vertexLength)
            nextVertices = existing
        } else {
            nextVertices = device.makeBuffer(bytes: vertexPointer, length: vertexLength, options: [])
        }

        let nextIndices: MTLBuffer?
        if let existing = existingIndices, existing.length >= indexLength {
            existing.contents().copyMemory(from: indexPointer, byteCount: indexLength)
            nextIndices = existing
        } else {
            nextIndices = device.makeBuffer(bytes: indexPointer, length: indexLength, options: [])
        }

        guard let nextVertices, let nextIndices else {
            lock.withCritical {
                indicesCount = 0
                verticesBuffer = nil
                indicesBuffer = nil
                originOffset = origin
            }
            return
        }

        lock.withCritical {
            vertexBufferSlots[slot] = nextVertices
            indexBufferSlots[slot] = nextIndices
            verticesBuffer = nextVertices
            indicesBuffer = nextIndices
            indicesCount = Int(indices.elementCount)
            originOffset = origin
        }
    }

    func setOrigin(_ origin: MCVec3D) {
        lock.withCritical {
            originOffset = origin
        }
    }

    func loadTexture(_ context: MCRenderingContextInterface?, textureHolder: MCTextureHolderInterface?) {
        loadTextureMap(context, kind: .BASE_COLOR, textureHolder: textureHolder)
    }

    func loadTextureMap(_ context: MCRenderingContextInterface?, kind: MCTriangleMeshTextureKind, textureHolder: MCTextureHolderInterface?) {
        let slot = Int(kind.rawValue)
        guard slot >= 0 && slot < textures.count else { return }
        let nextTexture = (textureHolder as? TextureHolder)?.texture
        lock.withCritical {
            textures[slot] = nextTexture
        }
    }

    func asGraphicsObject() -> MCGraphicsObjectInterface? { self }
}
