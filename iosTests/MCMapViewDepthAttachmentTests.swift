#if canImport(UIKit)
    import Metal
    import UIKit
    import XCTest

    @testable import MapCore

    @MainActor
    final class MCMapViewDepthAttachmentTests: XCTestCase {
        func testMainDepthAttachmentCanBeRetainedForTemporaryPass() throws {
            guard MTLCreateSystemDefaultDevice() != nil else { throw XCTSkip("Metal device required") }

            let view = MCMapView()
            let device = try XCTUnwrap(view.device)
            let pass = MTLRenderPassDescriptor()
            let size = CGSize(width: 4, height: 4)
            view.ensureMainDepthAttachment(pass, drawableSize: size)
            let depth = try XCTUnwrap(pass.depthAttachment.texture)
            XCTAssertTrue(depth === pass.stencilAttachment.texture)
            XCTAssertEqual(depth.storageMode, .private)
            XCTAssertEqual(depth.width, 4)
            XCTAssertEqual(depth.height, 4)

            let colorDescriptor = MTLTextureDescriptor.texture2DDescriptor(
                pixelFormat: .rgba8Unorm, width: 4, height: 4, mipmapped: false)
            colorDescriptor.storageMode = .private
            colorDescriptor.usage = [.renderTarget]
            pass.colorAttachments[0].texture = try XCTUnwrap(device.makeTexture(descriptor: colorDescriptor))
            pass.colorAttachments[0].loadAction = .clear
            pass.colorAttachments[0].storeAction = .dontCare

            let context = RenderingContext()
            let command = try XCTUnwrap(MetalContext.current.commandQueue.makeCommandBuffer())
            let precedingOffscreenPass = MTLRenderPassDescriptor()
            context.captureRenderPass(precedingOffscreenPass)
            context.prepareMainRenderPass(commandBuffer: command, descriptor: pass)
            let original = try XCTUnwrap(command.makeRenderCommandEncoder(descriptor: pass))
            context.encoder = original

            let temporary = MTLRenderPassDescriptor()
            temporary.colorAttachments[0].texture = try XCTUnwrap(device.makeTexture(descriptor: colorDescriptor))
            temporary.colorAttachments[0].loadAction = .clear
            temporary.colorAttachments[0].storeAction = .store
            let resumed = try XCTUnwrap(context.withTemporaryRenderPass(temporary, encode: { _ in }))
            resumed.endEncoding()
            command.commit()
            command.waitUntilCompleted()
            XCTAssertEqual(command.status, .completed, "\(String(describing: command.error))")
        }

        func testMemorylessFallbackDoesNotRequestDepthOrStencilStore() throws {
            guard MTLCreateSystemDefaultDevice() != nil else { throw XCTSkip("Metal device required") }
            let device = MetalContext.current.device
            let depthDescriptor = MTLTextureDescriptor.texture2DDescriptor(
                pixelFormat: MetalContext.depthPixelFormat, width: 4, height: 4, mipmapped: false)
            depthDescriptor.storageMode = .memoryless
            depthDescriptor.usage = [.renderTarget]
            guard let depth = device.makeTexture(descriptor: depthDescriptor) else {
                throw XCTSkip("Memoryless depth texture unavailable")
            }
            let pass = MTLRenderPassDescriptor()
            pass.depthAttachment.texture = depth
            pass.depthAttachment.storeAction = .dontCare
            pass.stencilAttachment.texture = depth
            pass.stencilAttachment.storeAction = .dontCare
            let command = try XCTUnwrap(MetalContext.current.commandQueue.makeCommandBuffer())

            RenderingContext().prepareMainRenderPass(commandBuffer: command, descriptor: pass)

            XCTAssertEqual(pass.depthAttachment.storeAction, .dontCare)
            XCTAssertEqual(pass.stencilAttachment.storeAction, .dontCare)
        }
    }
#endif
