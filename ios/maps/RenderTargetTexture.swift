//
//  RenderTargetTexture.swift
//  MapCore
//
//  Created by Nicolas Märki on 15.01.2025.
//

//
//  RenderTargetTexture.swift
//
//
//  Created by Nicolas Märki on 28.09.22.
//

import CoreImage
import Foundation
import MapCoreSharedModule
@preconcurrency import Metal

open class RenderTargetTexture: Identifiable, Equatable, MCRenderTargetInterface {
    /// Shared name of the depth target used by the mesh composite pass.
    public static let triangleMeshDepthTargetName = "triangle_mesh_depth"

    public let name: String
    public private(set) var isDepthPrepass = false
    /// Depth is stored and sampled later, as OpenGL does for the mesh composite.
    private var sampleableDepth = false
    private var keepsDepthForSampling: Bool { isDepthPrepass || sampleableDepth }
    // A fixed-size target ignores the viewport size it is prepared or queried with; used by the
    // terrain height field, which also stores a single float channel instead of a color image.
    private let fixedSize: MCVec2I?
    private let colorPixelFormat: MTLPixelFormat

    private var depthFrameNumber: UInt64?
    private var cached = false
    private var invalidated = true

    public func setCached(_ cached: Bool) {
        guard self.cached != cached else { return }
        self.cached = cached
        textures.removeAll()
        lastSize = MCVec2I(x: 0, y: 0)
        invalidated = true
    }

    public func invalidate() { invalidated = true }
    public func needsRender() -> Bool { !cached || invalidated || textures.isEmpty }
    public func didRender() { invalidated = false }

    public func getTexture(_ size: MCVec2I) -> (any MCTextureHolderInterface)? {
        let size = fixedSize ?? size
        guard cached, size.x > 0, size.y > 0 else { return nil }
        setSize(size)
        return textures.first.map { TextureHolder($0.color) }
    }

    private var textures: [(color: MTLTexture, depthStencil: MTLTexture)] = []

    public init(name: String = UUID().uuidString, fixedSize: MCVec2I? = nil, colorPixelFormat: MTLPixelFormat = MetalContext.colorPixelFormat) {
        self.name = name
        self.fixedSize = fixedSize
        self.colorPixelFormat = colorPixelFormat
    }

    public func prepareOffscreenEncoder(_ commandBuffer: MTLCommandBuffer?, size: MCVec2I, context: RenderingContext) -> MTLRenderCommandEncoder? {
        let size = fixedSize ?? size

        if size.x == 0 || size.y == 0 {
            return nil
        }

        depthFrameNumber = nil
        setSize(size)
        guard !textures.isEmpty else { return nil }

        let renderPassDescriptor = MTLRenderPassDescriptor()
        renderPassDescriptor.colorAttachments[0]?.loadAction = .clear
        renderPassDescriptor.colorAttachments[0]?.clearColor = .init(red: 0, green: 0, blue: 0.0, alpha: 0.0)
        renderPassDescriptor.colorAttachments[0]?.storeAction = .store
        renderPassDescriptor.depthAttachment.loadAction = .clear
        renderPassDescriptor.depthAttachment.storeAction = keepsDepthForSampling ? .store : .dontCare
        renderPassDescriptor.depthAttachment.clearDepth = 1.0
        renderPassDescriptor.stencilAttachment.loadAction = .clear
        // A combined depth/stencil texture must store both attachments together.
        renderPassDescriptor.stencilAttachment.storeAction = keepsDepthForSampling ? .store : .dontCare
        renderPassDescriptor.stencilAttachment.clearStencil = 0

        renderPassDescriptor
            .colorAttachments[0].texture = textures[cached ? 0 : context.currentBufferIndex].color
        renderPassDescriptor.depthAttachment.texture = textures[cached ? 0 : context.currentBufferIndex].depthStencil
        renderPassDescriptor.stencilAttachment.texture = textures[cached ? 0 : context.currentBufferIndex].depthStencil

        context.commandBuffer = commandBuffer
        context.captureRenderPass(renderPassDescriptor)
        if let renderEncoder = commandBuffer?.makeRenderCommandEncoder(descriptor: renderPassDescriptor) {
            renderEncoder.label = "Offscreen Encoder (\(name))"
            if isDepthPrepass { depthFrameNumber = context.frameNumber }
            return renderEncoder
        }

        return nil
    }

    private var lastSize: MCVec2I = MCVec2I(x: 0, y: 0)

    private func setSize(_ newSize: MCVec2I) {
        guard textures.isEmpty || lastSize.x != newSize.x || lastSize.y != newSize.y else {
            return
        }
        lastSize = newSize
        invalidated = true

        textures.removeAll(keepingCapacity: true)

        let colorDescriptor = MTLTextureDescriptor()
        colorDescriptor.textureType = .type2D
        colorDescriptor.usage = [.renderTarget, .shaderRead]
        colorDescriptor.storageMode = .private
        colorDescriptor.width = Int(newSize.x)
        colorDescriptor.height = Int(newSize.y)
        colorDescriptor.pixelFormat = colorPixelFormat

        let depthStencilDescriptor = MTLTextureDescriptor()
        depthStencilDescriptor.textureType = .type2D
        depthStencilDescriptor.usage = keepsDepthForSampling ? [.renderTarget, .shaderRead] : [.renderTarget]
        depthStencilDescriptor.storageMode = .private
        depthStencilDescriptor.width = Int(newSize.x)
        depthStencilDescriptor.height = Int(newSize.y)
        depthStencilDescriptor.pixelFormat = MetalContext.depthPixelFormat

        for _ in 0..<(cached ? 1 : RenderingContext.bufferCount) {
            guard
                let texture = MetalContext.current.device.makeTexture(descriptor: colorDescriptor),
                let depthStencilTexture = MetalContext.current.device.makeTexture(descriptor: depthStencilDescriptor)
            else {
                textures.removeAll(keepingCapacity: false)
                return
            }

            textures.append((color: texture, depthStencil: depthStencilTexture))
        }
    }

    public func texture(context: RenderingContext) -> MTLTexture? {
        return textures.indices.contains(cached ? 0 : context.currentBufferIndex) ? textures[cached ? 0 : context.currentBufferIndex].color : nil
    }

    public func depthStencilTexture(context: RenderingContext) -> MTLTexture? {
        return textures.indices.contains(context.currentBufferIndex) ? textures[context.currentBufferIndex].depthStencil : nil
    }

    /// Only uncached depth rendered in this frame may occlude moving overlays.
    public func currentFrameDepthTexture(context: RenderingContext) -> MTLTexture? {
        guard !cached, isDepthPrepass, depthFrameNumber == context.frameNumber else { return nil }
        return depthStencilTexture(context: context)
    }

    public func configureDepthPrepass() {
        guard !isDepthPrepass else { return }
        isDepthPrepass = true
        textures.removeAll(keepingCapacity: false)
        lastSize = MCVec2I(x: 0, y: 0)
    }

    public func configureSampleableDepth() {
        guard !sampleableDepth else { return }
        sampleableDepth = true
        textures.removeAll(keepingCapacity: false)
        lastSize = MCVec2I(x: 0, y: 0)
    }

    public static func == (lhs: RenderTargetTexture, rhs: RenderTargetTexture) -> Bool {
        return lhs.id == rhs.id
    }

    public func asGlRenderTargetInterface() -> (any MCOpenGlRenderTargetInterface)? {
        nil
    }
}
