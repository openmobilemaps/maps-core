import MapCoreSharedModule
import Metal
import XCTest

@testable import MapCore

final class RenderingContextTemporaryPassTests: XCTestCase {
    func testMainAttachmentsAndScissorSurviveTemporaryPasses() throws {
        try verifyPreservation(offscreen: false, samples: 1)
    }

    func testOffscreenAttachmentsAndScissorSurviveTemporaryPasses() throws {
        try verifyPreservation(offscreen: true, samples: 1)
    }

    func testMultisampleResolveSurvivesTemporaryPasses() throws {
        try verifyPreservation(offscreen: false, samples: 4)
    }

    func testOrdinaryOffscreenCaptureDoesNotStoreDepthOrStencil() throws {
        let device = MetalContext.current.device
        let depthDescriptor = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: .depth32Float_stencil8, width: 4, height: 4, mipmapped: false)
        depthDescriptor.storageMode = .private
        depthDescriptor.usage = [.renderTarget]
        let depth = try XCTUnwrap(device.makeTexture(descriptor: depthDescriptor))
        let pass = MTLRenderPassDescriptor()
        pass.depthAttachment.texture = depth
        pass.depthAttachment.storeAction = .dontCare
        pass.stencilAttachment.texture = depth
        pass.stencilAttachment.storeAction = .dontCare

        let context = RenderingContext()
        let command = try XCTUnwrap(MetalContext.current.commandQueue.makeCommandBuffer())
        context.commandBuffer = command
        context.captureRenderPass(pass)

        XCTAssertEqual(pass.depthAttachment.storeAction, .dontCare)
        XCTAssertEqual(pass.stencilAttachment.storeAction, .dontCare)
        let encoder = try XCTUnwrap(command.makeRenderCommandEncoder(descriptor: pass))
        context.encoder = encoder
        XCTAssertNil(context.withTemporaryRenderPass(MTLRenderPassDescriptor(), encode: { _ in }))
        encoder.endEncoding()
        command.commit()
        command.waitUntilCompleted()
        XCTAssertEqual(command.status, .completed, "\(String(describing: command.error))")
    }

    private func verifyPreservation(offscreen: Bool, samples: Int) throws {
        let device = MetalContext.current.device
        try XCTSkipUnless(device.supportsTextureSampleCount(samples))
        let context = RenderingContext()
        let command = try XCTUnwrap(MetalContext.current.commandQueue.makeCommandBuffer())
        let colorDescriptor = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: .rgba8Unorm, width: 4, height: 4, mipmapped: false)
        colorDescriptor.storageMode = .shared
        colorDescriptor.usage = [.renderTarget]
        let output = try XCTUnwrap(device.makeTexture(descriptor: colorDescriptor))
        let color: MTLTexture
        if samples > 1 {
            let multisample = colorDescriptor.copy() as! MTLTextureDescriptor
            multisample.textureType = .type2DMultisample
            multisample.sampleCount = samples
            multisample.storageMode = .private
            color = try XCTUnwrap(device.makeTexture(descriptor: multisample))
        } else {
            color = output
        }
        let depthDescriptor = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: .depth32Float_stencil8, width: 4, height: 4, mipmapped: false)
        depthDescriptor.storageMode = .private
        depthDescriptor.usage = [.renderTarget]
        depthDescriptor.sampleCount = samples
        if samples > 1 { depthDescriptor.textureType = .type2DMultisample }
        let depth = try XCTUnwrap(device.makeTexture(descriptor: depthDescriptor))
        let pass = MTLRenderPassDescriptor()
        pass.colorAttachments[0].texture = color
        pass.colorAttachments[0].clearColor = MTLClearColorMake(1, 0, 0, 1)
        pass.colorAttachments[0].loadAction = .clear
        pass.colorAttachments[0].storeAction = samples > 1 ? .multisampleResolve : .store
        if samples > 1 { pass.colorAttachments[0].resolveTexture = output }
        pass.depthAttachment.texture = depth
        pass.depthAttachment.clearDepth = 0.25
        pass.depthAttachment.loadAction = .clear
        pass.depthAttachment.storeAction = .dontCare
        pass.stencilAttachment.texture = depth
        pass.stencilAttachment.clearStencil = 3
        pass.stencilAttachment.loadAction = .clear
        pass.stencilAttachment.storeAction = .dontCare
        context.commandBuffer = command
        if offscreen {
            context.captureRenderPass(pass, retainingAttachmentsForTemporaryPass: true)
        } else {
            context.prepareMainRenderPass(commandBuffer: command, descriptor: pass)
        }
        let original = try XCTUnwrap(command.makeRenderCommandEncoder(descriptor: pass))
        context.encoder = original
        context.applyScissorRect(.init(x: 2, y: 0, width: 2, height: 4))
        let temporaryTexture = try XCTUnwrap(device.makeTexture(descriptor: colorDescriptor))
        let temporary = MTLRenderPassDescriptor()
        temporary.colorAttachments[0].texture = temporaryTexture
        temporary.colorAttachments[0].loadAction = .clear
        temporary.colorAttachments[0].storeAction = .store
        for _ in 0..<2 {
            let resumed = try XCTUnwrap(context.withTemporaryRenderPass(temporary, encode: { _ in }))
            XCTAssertTrue(resumed === context.encoder)
            XCTAssertFalse(resumed === original)
        }
        let library = try device.makeLibrary(
            source: """
                #include <metal_stdlib>
                using namespace metal;
                vertex float4 vertexMain(uint id [[vertex_id]]) {
                    float2 p[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
                    return float4(p[id], 0.5, 1);
                }
                fragment float4 fragmentMain() { return float4(0,1,0,1); }
                """, options: nil)
        let pipelineDescriptor = MTLRenderPipelineDescriptor()
        pipelineDescriptor.vertexFunction = library.makeFunction(name: "vertexMain")
        pipelineDescriptor.fragmentFunction = library.makeFunction(name: "fragmentMain")
        pipelineDescriptor.colorAttachments[0].pixelFormat = .rgba8Unorm
        pipelineDescriptor.depthAttachmentPixelFormat = .depth32Float_stencil8
        pipelineDescriptor.stencilAttachmentPixelFormat = .depth32Float_stencil8
        pipelineDescriptor.rasterSampleCount = samples
        let pipeline = try device.makeRenderPipelineState(descriptor: pipelineDescriptor)
        let stencil = MTLStencilDescriptor()
        stencil.stencilCompareFunction = .equal
        let depthState = MTLDepthStencilDescriptor()
        depthState.depthCompareFunction = .greater
        depthState.isDepthWriteEnabled = false
        depthState.frontFaceStencil = stencil
        depthState.backFaceStencil = stencil
        let resumed = try XCTUnwrap(context.encoder)
        resumed.setRenderPipelineState(pipeline)
        resumed.setDepthStencilState(try XCTUnwrap(device.makeDepthStencilState(descriptor: depthState)))
        resumed.setStencilReferenceValue(3)
        resumed.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        resumed.endEncoding()
        command.commit()
        command.waitUntilCompleted()
        XCTAssertEqual(command.status, .completed, "\(String(describing: command.error))")
        var pixels = [UInt8](repeating: 0, count: 4 * 4 * 4)
        pixels.withUnsafeMutableBytes {
            output.getBytes($0.baseAddress!, bytesPerRow: 16, from: MTLRegionMake2D(0, 0, 4, 4), mipmapLevel: 0)
        }
        for y in 0..<4 {
            for x in 0..<4 {
                let offset = (y * 4 + x) * 4
                XCTAssertEqual(Array(pixels[offset..<offset + 4]), x < 2 ? [255, 0, 0, 255] : [0, 255, 0, 255])
            }
        }
    }
}
