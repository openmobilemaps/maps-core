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

final class TexturedPolygon: BaseGraphicsObject, @unchecked Sendable {
    private let terrain = TerrainMeshBuffers()
    private var verticesBuffer: MTLBuffer?
    private var indicesBuffer: MTLBuffer?
    private var indicesCount = 0
    private var tessellationPatchCount = 0

    private var tessellationFactorsBuffer: MTLBuffer?
    private var is3d = false
    private var webMercator = false
    private var subdivisionFactor: Int32 = 0

    private var texture: MTLTexture?
    private var lookupTexture: MTLTexture?
    // terrain height field displacement (see set_terrain_displacement)
    private var terrainDisplacementParams = SIMD4<Float>(repeating: 0)
    private let shader: MCShaderProgramInterface

    private var renderPassStencilState: MTLDepthStencilState?
    private var renderPassDepthStencilState: MTLDepthStencilState?
    private var renderPassDepthNoWriteStencilState: MTLDepthStencilState?
    private var renderAsMask = false

    private let elevationSampler: MTLSamplerState
    private let nearestSampler: MTLSamplerState
    // Mipmapped textures (raster tiles) are filtered trilinearly and anisotropically.
    private let mipmappedSampler: MTLSamplerState
    private var samplerToUse = Sampler.magLinear

    init(shader: MCShaderProgramInterface, metalContext: MetalContext, label: String = "TexturedPolygon") {
        self.shader = shader
        elevationSampler = metalContext.samplerLibrary.value(Sampler.linear.rawValue)!
        nearestSampler = metalContext.samplerLibrary.value(Sampler.magNearest.rawValue)!
        mipmappedSampler = metalContext.samplerLibrary.value(Sampler.mipAnisotropic.rawValue)!
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(Sampler.magLinear.rawValue)!,
                label: label)

        updateTessellationFactors()
    }

    /// The shader supports terrain displacement even when displacement is disabled.
    private var usesTerrainCapableShader: Bool {
        guard let baseShader = shader as? BaseShader else {
            return false
        }
        return baseShader.shader == .quadTessellatedDisplaced
            || baseShader.shader == .quadTessellatedDisplacedSamplingVisualization
            || baseShader.shader == .texturedPolygonTessellatedDisplacedShader
            || baseShader.shader == .texturedPolygonTessellatedDisplacedSamplingVisualization
    }

    private var usesTessellation: Bool {
        guard let baseShader = shader as? BaseShader else {
            return false
        }
        return baseShader.shader == .quadTessellatedShader
            || baseShader.shader == .quadTessellatedSamplingVisualization
            || baseShader.shader == .quadTessellatedDisplaced
            || baseShader.shader == .quadTessellatedDisplacedSamplingVisualization
            || baseShader.shader == .texturedPolygonTessellatedShader
            || baseShader.shader == .texturedPolygonTessellatedSamplingVisualization
            || baseShader.shader == .texturedPolygonTessellatedDisplacedShader
            || baseShader.shader == .texturedPolygonTessellatedDisplacedSamplingVisualization
    }

    private func updateTessellationFactors() {
        let factorH = Half(pow(2, Float(subdivisionFactor))).bits
        var tessellationFactors = MTLTriangleTessellationFactorsHalf(
            edgeTessellationFactor: (factorH, factorH, factorH),
            insideTessellationFactor: factorH
        )

        tessellationFactorsBuffer.copyOrCreate(
            bytes: &tessellationFactors,
            length: MemoryLayout<MTLTriangleTessellationFactorsHalf>.stride,
            device: device)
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
            let indicesBuffer,
            indicesCount > 0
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

        // Without terrain, rasters bypass depth comparisons to composite in style order,
        // but still record sphere depth for later 3D content.
        let testsTerrainDepth = usesTerrainCapableShader && context.hasTerrainHeightField
        let writesSphereDepth = usesTerrainCapableShader || is3d
        // draped over a terrain depth written by another object: test only
        let writesDepth = (shader as? RasterShader)?.drapedDepthWritesDepth ?? true

        let usesTerrainMesh = is3d && terrain.prepare(device: device, hardware: usesTessellation)
        (shader as? BaseShader)?.terrainTessellationEnabled = usesTerrainMesh && usesTessellation

        if isMasked {
            if testsTerrainDepth {
                encoder.setDepthStencilState(maskDepthStencilState(for: renderPass, writesDepth: writesDepth))
            } else {
                encoder.setDepthStencilState(maskStencilState(for: renderPass, writesDepth: writesSphereDepth))
            }
            encoder.setStencilReferenceValue(maskStencilReference(for: renderPass))
        } else if let mask = context.mask, renderAsMask {
            encoder.setDepthStencilState(mask)
            encoder.setStencilReferenceValue(0b1100_0000)
        } else if renderPass.isPassMasked {
            if testsTerrainDepth, !writesDepth {
                if renderPassDepthNoWriteStencilState == nil {
                    renderPassDepthNoWriteStencilState = self.renderPassMaskDepthStencilState(writesDepth: false)
                }
                encoder.setDepthStencilState(renderPassDepthNoWriteStencilState)
            } else if testsTerrainDepth {
                if renderPassDepthStencilState == nil {
                    renderPassDepthStencilState = self.renderPassMaskDepthStencilState()
                }
                encoder.setDepthStencilState(renderPassDepthStencilState)
            } else {
                if renderPassStencilState == nil {
                    renderPassStencilState = self.renderPassMaskStencilState(writesDepth: writesSphereDepth)
                }
                encoder.setDepthStencilState(renderPassStencilState)
            }
            encoder.setStencilReferenceValue(0b0000_0000)
        } else {
            encoder.setDepthStencilState(
                testsTerrainDepth ? (writesDepth ? context.defaultMaskDepth : context.defaultMaskDepthNoWrite) : (writesSphereDepth ? context.defaultMaskDepthAlways : context.defaultMask))
        }

        if usesTessellation, let baseShader = shader as? BaseShader {
            let visualizeSampling =
                baseShader.shader == .quadTessellatedSamplingVisualization
                || baseShader.shader == .quadTessellatedDisplacedSamplingVisualization
                || baseShader.shader == .texturedPolygonTessellatedSamplingVisualization
                || baseShader.shader == .texturedPolygonTessellatedDisplacedSamplingVisualization
            // A flat tile of a displaced layer keeps the displaced pipeline (displacement off in
            // its parameters) so its depth is encoded like that of the draped tiles it is tested
            // against.
            let pipelineType: PipelineType
            if !usesTerrainCapableShader {
                pipelineType =
                    visualizeSampling
                    ? .texturedPolygonTessellatedSamplingVisualization
                    : .texturedPolygonTessellatedShader
            } else {
                pipelineType =
                    visualizeSampling
                    ? .texturedPolygonTessellatedDisplacedSamplingVisualization
                    : .texturedPolygonTessellatedDisplacedShader
            }
            baseShader.preparePipeline(type: pipelineType)
        } else {
            shader.setupProgram(context)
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
        encoder.setVertexSamplerState(elevationSampler, index: 0)

        if let texture {
            encoder.setFragmentTexture(texture, index: 0)
        }
        if let lookupTexture {
            encoder.setFragmentTexture(lookupTexture, index: 1)
        } else if let texture {
            encoder.setFragmentTexture(texture, index: 1)
        }

        if usesTessellation {
            guard let tessellationFactorsBuffer else {
                return
            }
            encoder.setVertexBytes(&self.is3d, length: MemoryLayout<Bool>.stride, index: 5)
            encoder.setVertexBytes(&self.webMercator, length: MemoryLayout<Bool>.stride, index: 7)
            // Metal copies these parameters so in-flight frames keep their own values.
            encoder.setVertexBytes(&terrainDisplacementParams, length: MemoryLayout<SIMD4<Float>>.stride, index: 6)
            encoder.setTessellationFactorBuffer(tessellationFactorsBuffer, offset: 0, instanceStride: 0)
            if usesTerrainMesh {
                terrain.draw(encoder: encoder, device: device, vp: vpMatrix, model: mMatrix, origin: origin, context: context)
                return
            }

            // Triangle tessellation already defines its winding in PipelineLibrary.
            // Preserve the pass's cull mode so terrain undersides do not write depth.
            encoder.drawIndexedPatches(
                numberOfPatchControlPoints: 3,
                patchStart: 0,
                patchCount: tessellationPatchCount,
                patchIndexBuffer: nil,
                patchIndexBufferOffset: 0,
                controlPointIndexBuffer: indicesBuffer,
                controlPointIndexBufferOffset: 0,
                instanceCount: 1,
                baseInstance: 0)
            #if HARDWARE_TESSELLATION_WIREFRAME_METAL
                if !renderAsMask {
                    let wireframePipelineType: PipelineType =
                        testsTerrainDepth
                        ? .texturedPolygonTessellatedDisplacedWireframeShader
                        : .texturedPolygonTessellatedWireframeShader
                    let wireframePipeline = MetalContext.current.pipelineLibrary.value(
                        Pipeline(
                            type: wireframePipelineType,
                            blendMode: (shader as? BaseShader)?.blendMode ?? .NORMAL)
                    )
                    if let wireframePipeline {
                        context.setRenderPipelineStateIfNeeded(wireframePipeline)
                    }
                    encoder.setTriangleFillMode(.lines)
                    encoder.drawIndexedPatches(
                        numberOfPatchControlPoints: 3,
                        patchStart: 0,
                        patchCount: tessellationPatchCount,
                        patchIndexBuffer: nil,
                        patchIndexBufferOffset: 0,
                        controlPointIndexBuffer: indicesBuffer,
                        controlPointIndexBufferOffset: 0,
                        instanceCount: 1,
                        baseInstance: 0)
                    encoder.setTriangleFillMode(.fill)
                }
            #endif
        } else {
            if usesTerrainMesh {
                terrain.draw(encoder: encoder, device: device, vp: vpMatrix, model: mMatrix, origin: origin, context: context)
                return
            }
            encoder.drawIndexedPrimitives(
                type: .triangle,
                indexCount: indicesCount,
                indexType: .uint16,
                indexBuffer: indicesBuffer,
                indexBufferOffset: 0)
        }
    }
}

extension TexturedPolygon: MCMaskingObjectInterface {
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

extension TexturedPolygon: MCTexturedPolygonInterface {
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
            terrain.setSubdivisionFactor(factor)
            let factor = max(0, min(factor, 5))
            if self.subdivisionFactor != factor {
                self.subdivisionFactor = factor
                self.updateTessellationFactors()
            }
        }
    }

    func setTextureProjection(_ projection: MCTextureProjection) {
        lock.withCritical {
            self.webMercator = projection == .WEB_MERCATOR
            terrain.webMercator = self.webMercator
        }
    }

    func setVertices(_ vertices: MCSharedBytes, indices: MCSharedBytes, origin: MCVec3D, is3d: Bool) {
        lock.withCritical {
            if self.is3d != is3d {
                // Cached pass states depend on whether sphere depth is written.
                renderPassStencilState = nil
            }
            self.is3d = is3d
            terrain.origin = origin
            if usesTessellation, let v = UnsafeRawPointer(bitPattern: Int(vertices.address)), let i = UnsafeRawPointer(bitPattern: Int(indices.address)) {
                terrain.vertices = Data(bytes: v, count: Int(vertices.elementCount * vertices.bytesPerElement))
                terrain.indices = Data(bytes: i, count: Int(indices.elementCount * indices.bytesPerElement))
            }
            if !usesTessellation, let v = UnsafeRawPointer(bitPattern: Int(vertices.address)), let i = UnsafeRawPointer(bitPattern: Int(indices.address)) {
                terrain.setSoftwareGeometry(
                    Data(bytes: v, count: Int(vertices.elementCount * vertices.bytesPerElement)),
                    indices: Data(bytes: i, count: Int(indices.elementCount * indices.bytesPerElement)), origin: origin)
            }
            // Encoded frames retain these buffers until the GPU finishes reading them.
            self.verticesBuffer = device.makeBuffer(from: vertices)
            self.indicesBuffer = device.makeBuffer(from: indices)
            if self.verticesBuffer != nil, self.indicesBuffer != nil {
                self.indicesCount = Int(indices.elementCount)
                self.tessellationPatchCount = usesTessellation ? Int(indices.elementCount) / 3 : 0
            } else {
                self.indicesCount = 0
                self.tessellationPatchCount = 0
            }
            self.originOffset = origin
        }
    }

    func loadTexture(_ context: MCRenderingContextInterface?, textureHolder: MCTextureHolderInterface?) {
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
        guard let textureHolder = textureHolder as? TextureHolder else {
            fatalError("unexpected TextureHolder")
        }
        let lookupHolder = lookupHolder as? TextureHolder
        lock.withCritical {
            texture = textureHolder.texture
            lookupTexture = lookupHolder?.texture
        }
    }

    func setTerrainDisplacement(_ enabled: Bool, heightOffset: Float) {
        lock.withCritical {
            terrainDisplacementParams = SIMD4<Float>(enabled ? 1 : 0, heightOffset, 0, 0)
            terrain.displacementEnabled = enabled
            terrain.heightOffset = heightOffset
        }
    }

    func removeTexture() {
        lock.withCritical {
            texture = nil
            lookupTexture = nil
        }
    }

    func asGraphicsObject() -> MCGraphicsObjectInterface? {
        self
    }
}
