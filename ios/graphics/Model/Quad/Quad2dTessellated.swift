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

final class Quad2dTessellated: BaseGraphicsObject, @unchecked Sendable {
    private var verticesBuffer: MTLBuffer?

    private var tessellationFactorsBuffer: MTLBuffer?
    private var is3d = false
    private var webMercator = false
    private var subdivisionFactor: Int32 = 0

    private var texture: MTLTexture?
    private var lookupTexture: MTLTexture?

    private var shader: MCShaderProgramInterface

    private var stencilState: MTLDepthStencilState?
    private var renderPassStencilState: MTLDepthStencilState?

    private var renderAsMask = false

    private var frame: MCQuad3dD?
    private var textureCoordinates: MCRectD?

    private var nearestSampler: MTLSamplerState
    // Mipmapped textures (raster tiles) are filtered trilinearly and anisotropically.
    private let mipmappedSampler: MTLSamplerState

    private var samplerToUse = Sampler.magLinear

    init(
        shader: MCShaderProgramInterface, metalContext: MetalContext,
        label: String = "Quad2dTessellated"
    ) {
        self.shader = shader
        nearestSampler = metalContext.samplerLibrary.value(
            Sampler.magNearest.rawValue)!
        mipmappedSampler = metalContext.samplerLibrary.value(Sampler.mipAnisotropic.rawValue)!
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(
                    Sampler.magLinear.rawValue)!,
                label: label)

        let factorH = Half(pow(2, Float(self.subdivisionFactor))).bits

        var tessellationFactors = MTLQuadTessellationFactorsHalf(
            edgeTessellationFactor: (factorH, factorH, factorH, factorH),
            insideTessellationFactor: (factorH, factorH)
        )

        self.tessellationFactorsBuffer.copyOrCreate(
            bytes: &tessellationFactors,
            length: MemoryLayout<MTLQuadTessellationFactorsHalf>.stride,
            device: device)
    }

    private func setupStencilStates() {
        let ss2 = MTLStencilDescriptor()
        ss2.stencilCompareFunction = .equal
        ss2.stencilFailureOperation = .zero
        ss2.depthFailureOperation = .keep
        ss2.depthStencilPassOperation = .keep
        // Masked draw passes only read the geometry-mask bits prepared by mask objects.
        ss2.readMask = 0b1100_0000
        ss2.writeMask = 0b0000_0000

        let s2 = MTLDepthStencilDescriptor()
        s2.frontFaceStencil = ss2
        s2.backFaceStencil = ss2

        stencilState = device.makeDepthStencilState(descriptor: s2)
    }

    override func isReady() -> Bool {
        guard ready else {
            return false
        }
        if shader is AlphaShader || shader is RasterShader {
            return texture != nil
        }
        return true
    }

    override func render(
        encoder: MTLRenderCommandEncoder,
        context: RenderingContext,
        renderPass: MCRenderPassConfig,
        vpMatrix: Int64,
        mMatrix: Int64,
        origin: MCVec3D,
        isMasked: Bool,
        screenPixelAsRealMeterFactor _: Double,
        isScreenSpaceCoords: Bool
    ) {
        lock.lock()
        defer {
            lock.unlock()
        }

        guard isReady(),
            let verticesBuffer,
            let tessellationFactorsBuffer
        else { return }

        if shader is AlphaShader || shader is RasterShader, texture == nil {
            ready = false
            return
        }

        #if DEBUG
            encoder.pushDebugGroup(label)
            defer {
                encoder.popDebugGroup()
            }
        #endif

        if isMasked {
            // Tessellated quads apply masking after tessellation through the shared stencil contract.
            // Inverse reads target the cleared value for outside-of-mask rendering.
            encoder.setDepthStencilState(maskStencilState(for: renderPass, writesDepth: is3d))
            encoder.setStencilReferenceValue(maskStencilReference(for: renderPass))
        } else if renderAsMask {
            applyMaskWriteState(context: context, renderPass: renderPass)
        } else if renderPass.isPassMasked {
            // Self-masked passes use the low stencil bit independently of geometry-mask reads.
            if renderPassStencilState == nil {
                renderPassStencilState = self.renderPassMaskStencilState(writesDepth: is3d)
            }

            encoder.setDepthStencilState(renderPassStencilState)
            encoder.setStencilReferenceValue(0b0000_0000)
        } else {
            // Globe rasters composite in style order but record sphere depth for later 3D content.
            encoder.setDepthStencilState(is3d ? context.defaultMaskDepthAlways : context.defaultMask)
        }

        if renderAsMask {
            shader.setupMaskProgram(context)
        } else {
            shader.setupProgram(context)
        }
        defer {
            if renderAsMask {
                shader.finishMaskProgram()
            }
        }
        shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)

        encoder.setVertexBuffer(verticesBuffer, offset: 0, index: 0)

        if shader.usesModelMatrix() {
            if let mMatrixPointer = UnsafeRawPointer(bitPattern: Int(mMatrix)) {
                encoder.setVertexBytes(mMatrixPointer, length: 64, index: 2)
            }
        }

        setOriginOffsetBytes(encoder: encoder, origin: origin, index: 3)

        if samplerToUse == .magNearest {
            encoder.setFragmentSamplerState(nearestSampler, index: 0)
        } else if (texture?.mipmapLevelCount ?? 1) > 1 {
            encoder.setFragmentSamplerState(mipmappedSampler, index: 0)
        } else {
            encoder.setFragmentSamplerState(sampler, index: 0)
        }

        if let texture {
            encoder.setFragmentTexture(texture, index: 0)
        }
        if let lookupTexture {
            encoder.setFragmentTexture(lookupTexture, index: 1)
        } else if let texture {
            encoder.setFragmentTexture(texture, index: 1)
        }

        encoder.setVertexBytes(&self.is3d, length: MemoryLayout<Bool>.stride, index: 5)
        encoder.setVertexBytes(&self.webMercator, length: MemoryLayout<Bool>.stride, index: 7)

        encoder.setTessellationFactorBuffer(tessellationFactorsBuffer, offset: 0, instanceStride: 0)

        #if HARDWARE_TESSELLATION_WIREFRAME_METAL
            if !renderAsMask {
                let wireframePipeline = MetalContext.current.pipelineLibrary.value(
                    Pipeline(
                        type: .quadTessellatedWireframeShader,
                        blendMode: (shader as? BaseShader)?.blendMode ?? .NORMAL)
                )
                if let wireframePipeline {
                    context.setRenderPipelineStateIfNeeded(wireframePipeline)
                }
                encoder.setTriangleFillMode(.lines)
                encoder.drawPatches(
                    numberOfPatchControlPoints: 4,
                    patchStart: 0,
                    patchCount: 1,
                    patchIndexBuffer: nil,
                    patchIndexBufferOffset: 0,
                    instanceCount: 1,
                    baseInstance: 0)
                encoder.setTriangleFillMode(.fill)
                shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)
            }
        #endif

        encoder.drawPatches(
            numberOfPatchControlPoints: 4,
            patchStart: 0,
            patchCount: 1,
            patchIndexBuffer: nil,
            patchIndexBufferOffset: 0,
            instanceCount: 1,
            baseInstance: 0)
    }
}

extension Quad2dTessellated: MCMaskingObjectInterface {
    func render(
        asMask context: MCRenderingContextInterface?,
        renderPass: MCRenderPassConfig,
        vpMatrix: Int64,
        mMatrix: Int64,
        origin: MCVec3D,
        screenPixelAsRealMeterFactor: Double,
        isScreenSpaceCoords: Bool
    ) {
        guard isReady(),
            let context = context as? RenderingContext,
            let encoder = context.encoder
        else { return }

        renderAsMask = true
        defer { renderAsMask = false }

        render(
            encoder: encoder,
            context: context,
            renderPass: renderPass,
            vpMatrix: vpMatrix,
            mMatrix: mMatrix,
            origin: origin,
            isMasked: false,
            screenPixelAsRealMeterFactor: screenPixelAsRealMeterFactor,
            isScreenSpaceCoords: isScreenSpaceCoords)
    }
}

extension Quad2dTessellated: MCQuad2dInterface {
    func setMinMagFilter(_ filterType: MCTextureFilterType) {
        switch filterType {
            case .NEAREST:
                samplerToUse = .magNearest
            case .LINEAR:
                samplerToUse = .magLinear
            default:
                break
        }
    }

    func setSubdivisionFactor(_ factor: Int32) {
        lock.withCritical {
            if self.subdivisionFactor != factor {
                self.subdivisionFactor = factor

                let factorH = Half(pow(2, Float(self.subdivisionFactor))).bits

                var tessellationFactors = MTLQuadTessellationFactorsHalf(
                    edgeTessellationFactor: (factorH, factorH, factorH, factorH),
                    insideTessellationFactor: (factorH, factorH)
                )

                self.tessellationFactorsBuffer.copyOrCreate(
                    bytes: &tessellationFactors,
                    length: MemoryLayout<MTLQuadTessellationFactorsHalf>.stride,
                    device: device)
            }
        }
    }

    func setTextureProjection(_ projection: MCTextureProjection) {
        lock.withCritical {
            self.webMercator = projection == .WEB_MERCATOR
        }
    }

    func setFrame(
        _ frame: MCQuad3dD, textureCoordinates: MCRectD, origin: MCVec3D, is3d: Bool
    ) {
        var vertices: [Vertex3DTextureTessellated] = []

        func transform(_ coordinate: MCVec3D) -> MCVec3D {
            if is3d {
                let x = 1.0 * sin(coordinate.y) * cos(coordinate.x) - origin.x
                let y = 1.0 * cos(coordinate.y) - origin.y
                let z = -1.0 * sin(coordinate.y) * sin(coordinate.x) - origin.z
                return MCVec3D(x: x, y: y, z: z)
            } else {
                let x = coordinate.x - origin.x
                let y = coordinate.y - origin.y
                return MCVec3D(x: x, y: y, z: 0)
            }
        }

        /*
         The quad is made out of 4 vertices as following
         B----C
         |    |
         |    |
         A----D
         Where A-C are joined to form two triangles
         */
        vertices = [
            Vertex3DTextureTessellated(
                position: transform(frame.topLeft),
                frameCoordX: frame.topLeft.xF,
                frameCoordY: frame.topLeft.yF,
                textureU: textureCoordinates.xF,
                textureV: textureCoordinates.yF),  // B
            Vertex3DTextureTessellated(
                position: transform(frame.topRight),
                frameCoordX: frame.topRight.xF,
                frameCoordY: frame.topRight.yF,
                textureU: textureCoordinates.xF + textureCoordinates.widthF,
                textureV: textureCoordinates.yF),  // C
            Vertex3DTextureTessellated(
                position: transform(frame.bottomLeft),
                frameCoordX: frame.bottomLeft.xF,
                frameCoordY: frame.bottomLeft.yF,
                textureU: textureCoordinates.xF,
                textureV: textureCoordinates.yF + textureCoordinates.heightF),  // A
            Vertex3DTextureTessellated(
                position: transform(frame.bottomRight),
                frameCoordX: frame.bottomRight.xF,
                frameCoordY: frame.bottomRight.yF,
                textureU: textureCoordinates.xF + textureCoordinates.widthF,
                textureV: textureCoordinates.yF + textureCoordinates.heightF),  // D
        ]

        lock.withCritical {
            if self.is3d != is3d {
                // Cached pass states depend on whether sphere depth is written.
                renderPassStencilState = nil
            }
            self.is3d = is3d
            self.originOffset = origin
            self.frame = frame
            self.textureCoordinates = textureCoordinates
            self.verticesBuffer.copyOrCreate(
                bytes: vertices,
                length: MemoryLayout<Vertex3DTextureTessellated>.stride * vertices.count,
                device: device)
        }
    }

    func loadTexture(
        _ context: MCRenderingContextInterface?,
        textureHolder: MCTextureHolderInterface?
    ) {
        guard let textureHolder = textureHolder as? TextureHolder else {
            fatalError("unexpected TextureHolder")
        }
        lock.withCritical {
            texture = textureHolder.texture
            lookupTexture = nil
        }
    }

    func loadTextures(
        _ context: MCRenderingContextInterface?,
        textureHolder: MCTextureHolderInterface?,
        lookupHolder: MCTextureHolderInterface?
    ) {
        // The tessellated (non-displaced) quad has no elevation stage; only the lookup sprite is used.
        guard let textureHolder = textureHolder as? TextureHolder else {
            fatalError("unexpected TextureHolder")
        }
        let lookupHolder = lookupHolder as? TextureHolder
        lock.withCritical {
            texture = textureHolder.texture
            lookupTexture = lookupHolder?.texture
        }
    }

    // terrain displacement is only supported by Quad2dTessellatedDisplaced
    func setTerrainDisplacement(_ enabled: Bool, heightOffset: Float) {}

    func removeTexture() {
        lock.withCritical {
            texture = nil
            lookupTexture = nil
        }
    }

    func asGraphicsObject() -> MCGraphicsObjectInterface? {
        self
    }

    func asMaskingObject() -> MCMaskingObjectInterface? { self }
}
