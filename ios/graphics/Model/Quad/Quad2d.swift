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

final class Quad2d: BaseGraphicsObject, @unchecked Sendable {
    private let terrain = TerrainMeshBuffers()
    private var verticesBuffer: MTLBuffer?

    private var indicesBuffer: MTLBuffer?
    private let sharedIndexBuffers: Quad2dIndexBuffers
    private var is3d = false

    private var indicesCount: Int = 0

    private var texture: MTLTexture?
    private var lookupTexture: MTLTexture?

    private var shader: MCShaderProgramInterface

    private var stencilState: MTLDepthStencilState?
    private var renderPassStencilState: MTLDepthStencilState?
    private var renderPassDepthStencilState: MTLDepthStencilState?

    private var renderAsMask = false

    private var subdivisionFactor: Int32 = 0
    private var webMercator = false

    private var frame: MCQuad3dD?
    private var textureCoordinates: MCRectD?
    private var indexSubdivision: Int32?

    private var nearestSampler: MTLSamplerState
    // Mipmapped textures (raster tiles) are filtered trilinearly and anisotropically.
    private let mipmappedSampler: MTLSamplerState

    private var samplerToUse = Sampler.magLinear

    init(
        shader: MCShaderProgramInterface, metalContext: MetalContext,
        label: String = "Quad2d"
    ) {
        self.shader = shader
        sharedIndexBuffers = metalContext.quadIndexBuffers
        nearestSampler = metalContext.samplerLibrary.value(
            Sampler.magNearest.rawValue)!
        mipmappedSampler = metalContext.samplerLibrary.value(Sampler.mipAnisotropic.rawValue)!
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(
                    Sampler.magLinear.rawValue)!,
                label: label)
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
        if shader is AlphaShader || shader is RasterShader || shader is TerrainHeightFieldBlitShader {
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
            let indicesBuffer
        else { return }

        if shader is AlphaShader || shader is RasterShader || shader is TerrainHeightFieldBlitShader, texture == nil {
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
            // Raster and quad models compare against the mask value chosen by the renderer.
            // Inverse reads target the cleared stencil value, which represents the outside area.
            encoder.setDepthStencilState(terrain.settings != nil && is3d ? maskDepthStencilState(for: renderPass) : maskStencilState(for: renderPass))
            encoder.setStencilReferenceValue(maskStencilReference(for: renderPass))
        } else if renderAsMask {
            applyMaskWriteState(context: context, renderPass: renderPass)
        } else if renderPass.isPassMasked {
            // Self-masked passes use the low stencil bit independently of geometry-mask reads.
            if terrain.settings != nil && is3d {
                if renderPassDepthStencilState == nil {
                    renderPassDepthStencilState = self.renderPassMaskDepthStencilState()
                }
                encoder.setDepthStencilState(renderPassDepthStencilState)
            } else {
                if renderPassStencilState == nil {
                    renderPassStencilState = self.renderPassMaskStencilState()
                }
                encoder.setDepthStencilState(renderPassStencilState)
            }
            encoder.setStencilReferenceValue(0b0000_0000)
        } else {
            encoder.setDepthStencilState(terrain.settings != nil && is3d ? context.defaultMaskDepth : context.defaultMask)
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

        if is3d, terrain.prepare(device: device, hardware: false) {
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

extension Quad2d: MCMaskingObjectInterface {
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

extension Quad2d: MCQuad2dInterface {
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
        let (optFrame, optTextureCoordinates, webMercator) = lock.withCritical {
            () -> (MCQuad3dD?, MCRectD?, Bool) in
            terrain.setSubdivisionFactor(factor)
            let factor = max(0, min(factor, 9))
            if self.subdivisionFactor != factor {
                self.subdivisionFactor = factor
                return (frame, textureCoordinates, self.webMercator)
            } else {
                return (nil, nil, self.webMercator)
            }
        }
        if let frame = optFrame,
            let textureCoordinates = optTextureCoordinates
        {
            setFrame(
                frame, textureCoordinates: textureCoordinates,
                origin: self.originOffset, is3d: is3d, webMercator: webMercator)
        }
    }

    func setTextureProjection(_ projection: MCTextureProjection) {
        let enabled = projection == .WEB_MERCATOR
        // The geometry is subdivided on the CPU, so a change requires rebuilding it.
        let (optFrame, optTextureCoordinates) = lock.withCritical {
            () -> (MCQuad3dD?, MCRectD?) in
            if self.webMercator != enabled {
                self.webMercator = enabled
                return (frame, textureCoordinates)
            } else {
                return (nil, nil)
            }
        }
        if let frame = optFrame,
            let textureCoordinates = optTextureCoordinates
        {
            setFrame(
                frame, textureCoordinates: textureCoordinates,
                origin: self.originOffset, is3d: is3d, webMercator: enabled)
        }
    }

    func setFrame(
        _ frame: MCQuad3dD, textureCoordinates: MCRectD, origin: MCVec3D, is3d: Bool
    ) {
        setFrame(
            frame, textureCoordinates: textureCoordinates, origin: origin, is3d: is3d,
            webMercator: lock.withCritical { self.webMercator })
    }

    private func setFrame(
        _ frame: MCQuad3dD, textureCoordinates: MCRectD, origin: MCVec3D, is3d: Bool,
        webMercator: Bool
    ) {
        let sFactor = lock.withCritical { terrain.settings == nil ? subdivisionFactor : 0 }
        let geometry = Quad2dGeometry(
            frame: frame, texture: textureCoordinates, origin: origin, is3d: is3d,
            webMercator: webMercator, subdivision: sFactor)
        let vertices = geometry.vertices()

        lock.withCritical {
            self.is3d = is3d
            self.originOffset = origin
            if is3d, sFactor == 0 {
                terrain.webMercator = webMercator
                terrain.setSoftwareGeometry(vertices.withUnsafeBytes { Data($0) }, indices: Data(), origin: origin, quad: true)
            }
            self.frame = frame
            self.textureCoordinates = textureCoordinates
            self.verticesBuffer.copyOrCreate(
                bytes: vertices,
                length: MemoryLayout<Vertex3DTexture>.stride * vertices.count,
                device: device)
            if indexSubdivision != sFactor || indicesBuffer == nil {
                indicesBuffer = sharedIndexBuffers.buffer(subdivision: sFactor)
                indexSubdivision = indicesBuffer == nil ? nil : sFactor
            }
            if verticesBuffer != nil, indicesBuffer != nil {
                indicesCount = sFactor == 0 ? 6 : (1 << Int(sFactor)) * (1 << Int(sFactor)) * 6
            } else {
                indicesCount = 0
            }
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
        // The flat quad has no elevation stage; the lookup sprite is the only secondary texture.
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
