import MapCoreSharedModule
import Metal
import XCTest

@testable import MapCore

final class ExternalDepthTests: XCTestCase {
    func testTriangleMeshDepthTargetIsShaderReadable() throws {
        let context = RenderingContext()
        let target = try XCTUnwrap(
            context.getCreateOffscreenRenderTarget(RenderTargetTexture.triangleMeshDepthTargetName) as? RenderTargetTexture)
        let command = try XCTUnwrap(MetalContext.current.commandQueue.makeCommandBuffer())
        let encoder = try XCTUnwrap(
            target.prepareOffscreenEncoder(command, size: .init(x: 4, y: 4), context: context))
        encoder.endEncoding()
        let depth = try XCTUnwrap(target.depthStencilTexture(context: context))
        XCTAssertTrue(depth.usage.contains(.shaderRead))

        let device = MetalContext.current.device
        let library = try device.makeLibrary(
            source: """
                #include <metal_stdlib>
                using namespace metal;
                vertex float4 vertexMain(uint id [[vertex_id]]) {
                    float2 p[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
                    return float4(p[id], 0, 1);
                }
                fragment float4 fragmentMain(float4 position [[position]],
                                             depth2d<float> meshDepthTexture [[texture(0)]],
                                             sampler depthSampler [[sampler(0)]]) {
                    float meshDepth = meshDepthTexture.sample(depthSampler, position.xy / float2(4.0));
                    return float4(meshDepth, 0, 0, 1);
                }
                """, options: nil)
        let pipelineDescriptor = MTLRenderPipelineDescriptor()
        pipelineDescriptor.vertexFunction = library.makeFunction(name: "vertexMain")
        pipelineDescriptor.fragmentFunction = library.makeFunction(name: "fragmentMain")
        pipelineDescriptor.colorAttachments[0].pixelFormat = MetalContext.colorPixelFormat
        let pipeline = try device.makeRenderPipelineState(descriptor: pipelineDescriptor)
        let colorDescriptor = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: MetalContext.colorPixelFormat, width: 4, height: 4, mipmapped: false)
        colorDescriptor.usage = .renderTarget
        colorDescriptor.storageMode = .private
        let color = try XCTUnwrap(device.makeTexture(descriptor: colorDescriptor))
        let pass = MTLRenderPassDescriptor()
        pass.colorAttachments[0].texture = color
        pass.colorAttachments[0].loadAction = .clear
        pass.colorAttachments[0].storeAction = .store
        let sample = try XCTUnwrap(command.makeRenderCommandEncoder(descriptor: pass))
        sample.setRenderPipelineState(pipeline)
        sample.setFragmentTexture(depth, index: 0)
        let samplerDescriptor = MTLSamplerDescriptor()
        samplerDescriptor.minFilter = .nearest
        samplerDescriptor.magFilter = .nearest
        sample.setFragmentSamplerState(try XCTUnwrap(device.makeSamplerState(descriptor: samplerDescriptor)), index: 0)
        sample.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        sample.endEncoding()
        command.commit()
        command.waitUntilCompleted()
        XCTAssertEqual(command.status, .completed, "\(String(describing: command.error))")
    }

    func testExternalDepthOccludesWithoutChangingMainDepth() throws {
        let device = MetalContext.current.device
        let context = RenderingContext()
        let target = RenderTargetTexture(name: "test-terrain-depth")
        target.configureDepthPrepass()
        let library = try device.makeLibrary(
            source: """
                #include <metal_stdlib>
                using namespace metal;
                vertex float4 vertexMain(uint id [[vertex_id]]) {
                    float2 p[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
                    return float4(p[id], 0, 1);
                }
                struct Output { float4 color [[color(0)]]; float depth [[depth(any)]]; };
                fragment Output fragmentMain(float4 p [[position]], constant int &mode [[buffer(0)]]) {
                    if (mode == 0) return { float4(0), p.x < 16 ? 0.25f : 0.75f };
                    if (mode == 1) return { float4(0,0,1,1), 0.5f };
                    if (mode == 2) return { float4(1,0,0,1), 0.8f };
                    return { float4(0,1,0,1), 0.99f };
                }
                """, options: nil)
        let pipelineDescriptor = MTLRenderPipelineDescriptor()
        pipelineDescriptor.vertexFunction = library.makeFunction(name: "vertexMain")
        pipelineDescriptor.fragmentFunction = library.makeFunction(name: "fragmentMain")
        pipelineDescriptor.colorAttachments[0].pixelFormat = MetalContext.colorPixelFormat
        pipelineDescriptor.depthAttachmentPixelFormat = MetalContext.depthPixelFormat
        pipelineDescriptor.stencilAttachmentPixelFormat = MetalContext.depthPixelFormat
        let pipeline = try device.makeRenderPipelineState(descriptor: pipelineDescriptor)
        func state(_ comparison: MTLCompareFunction, write: Bool = false) throws -> MTLDepthStencilState {
            let d = MTLDepthStencilDescriptor()
            d.depthCompareFunction = comparison
            d.isDepthWriteEnabled = write
            return try XCTUnwrap(device.makeDepthStencilState(descriptor: d))
        }
        let writeDepth = try state(.always, write: true)
        let readDepth = try state(.lessEqual)
        let overlay = try state(.always)
        func texture(_ format: MTLPixelFormat, size: Int, readable: Bool = false) throws -> MTLTexture {
            let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: format, width: size, height: size, mipmapped: false)
            d.usage = .renderTarget
            d.storageMode = readable ? .shared : .private
            return try XCTUnwrap(device.makeTexture(descriptor: d))
        }
        func draw(_ encoder: MTLRenderCommandEncoder, mode: Int32, depth: MTLDepthStencilState) {
            encoder.setRenderPipelineState(pipeline)
            encoder.setDepthStencilState(depth)
            var mode = mode
            encoder.setFragmentBytes(&mode, length: 4, index: 0)
            encoder.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        }

        // Repeat through the triple-buffer rotation and a resize.
        for size in [32, 48, 32, 48] {
            context.beginFrame()
            context.setViewportSize(.init(x: Int32(size), y: Int32(size)))
            let command = try XCTUnwrap(MetalContext.current.commandQueue.makeCommandBuffer())
            let color = try texture(MetalContext.colorPixelFormat, size: size, readable: true)
            let depth = try texture(MetalContext.depthPixelFormat, size: size)
            let descriptor = MTLRenderPassDescriptor()
            descriptor.colorAttachments[0].texture = color
            descriptor.colorAttachments[0].loadAction = .clear
            descriptor.colorAttachments[0].clearColor = MTLClearColorMake(1, 1, 1, 1)
            descriptor.colorAttachments[0].storeAction = .store
            descriptor.depthAttachment.texture = depth
            descriptor.depthAttachment.loadAction = .clear
            descriptor.depthAttachment.clearDepth = 0.9
            descriptor.stencilAttachment.texture = depth
            descriptor.stencilAttachment.loadAction = .clear
            // Old frames must not be returned before this frame's producer pass.
            XCTAssertNil(target.currentFrameDepthTexture(context: context))
            let terrain = try XCTUnwrap(target.prepareOffscreenEncoder(command, size: context.getViewportSize(), context: context))
            draw(terrain, mode: 0, depth: writeDepth)
            terrain.endEncoding()
            let wrongSize = RenderTargetTexture()
            wrongSize.configureDepthPrepass()
            let wrongEncoder = try XCTUnwrap(
                wrongSize.prepareOffscreenEncoder(
                    command, size: .init(x: Int32(size * 2), y: Int32(size * 2)), context: context))
            wrongEncoder.endEncoding()
            context.prepareMainRenderPass(commandBuffer: command, descriptor: descriptor)
            let main = try XCTUnwrap(command.makeRenderCommandEncoder(descriptor: descriptor))
            context.encoder = main

            let unavailable = RenderTargetTexture()
            unavailable.configureDepthPrepass()
            XCTAssertFalse(context.setDepthTestTarget(unavailable))
            XCTAssertFalse(context.setDepthTestTarget(wrongSize))
            XCTAssertTrue(context.setDepthTestTarget(target))
            draw(try XCTUnwrap(context.encoder), mode: 1, depth: readDepth)
            XCTAssertTrue(context.setDepthTestTarget(nil))

            // After returning from external depth, the main pass can still be
            // interrupted for an outline's temporary horizontal pass.
            let temporary = MTLRenderPassDescriptor()
            temporary.colorAttachments[0].texture = try texture(MetalContext.colorPixelFormat, size: size)
            temporary.colorAttachments[0].loadAction = .clear
            temporary.colorAttachments[0].storeAction = .store
            XCTAssertNotNil(context.withTemporaryRenderPass(temporary, encode: { _ in }))

            // Red must pass against the untouched main depth (0.9), not terrain (0.25/0.75).
            let restored = try XCTUnwrap(context.encoder)
            restored.setScissorRect(.init(x: 0, y: size - 4, width: size, height: 4))
            draw(restored, mode: 2, depth: readDepth)
            // Labels deliberately ignore terrain and main depth.
            restored.setScissorRect(.init(x: 0, y: 0, width: size, height: 4))
            draw(restored, mode: 3, depth: overlay)
            restored.endEncoding()
            command.commit()
            command.waitUntilCompleted()
            XCTAssertEqual(command.status, .completed, "\(String(describing: command.error))")
            var pixels = [UInt8](repeating: 0, count: size * size * 4)
            color.getBytes(&pixels, bytesPerRow: size * 4, from: MTLRegionMake2D(0, 0, size, size), mipmapLevel: 0)
            func rgb(_ x: Int, _ y: Int) -> [UInt8] {
                let i = (y * size + x) * 4
                return [pixels[i + 2], pixels[i + 1], pixels[i]]
            }
            XCTAssertEqual(rgb(8, size / 2), [255, 255, 255], "Ridge hides the connector")
            XCTAssertEqual(rgb(24, size / 2), [0, 0, 255], "Connector remains visible in front of terrain")
            XCTAssertEqual(rgb(8, size - 2), [255, 0, 0], "Main depth is preserved")
            XCTAssertEqual(rgb(24, size - 2), [255, 0, 0], "Main depth is preserved")
            XCTAssertEqual(rgb(8, 2), [0, 255, 0], "Labels stay above the terrain")
        }
    }
}
