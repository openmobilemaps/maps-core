//
//  RenderToImageRenderPass.swift
//  MapCore
//
//  Created by Marco Zimmermann on 22.04.2025.
//

import CoreImage
import Foundation
@preconcurrency import Metal

#if canImport(UIKit)
    import UIKit
#elseif canImport(AppKit)
    import AppKit
#endif

class RenderToImageRenderPass {
    private var offlineRenderPass: MTLRenderPassDescriptor? = nil
    private var depthVisualizationPipeline: MTLRenderPipelineState? = nil

    private let device: MTLDevice

    // MARK: - Init

    init(device: MTLDevice) {
        self.device = device
    }

    // MARK: - Public

    public func getRenderpass(
        size: CGSize,
        clearColor: MTLClearColor,
        outputMode: MapImageRenderOutputMode
    ) -> MTLRenderPassDescriptor? {
        // Always allocate a fresh render pass + texture. Callers like
        // `IosOffscreenMapRenderHelper` issue two consecutive renders on the same MCMapView;
        // reusing the same texture between them risks residual state from the first render
        // bleeding into the second (the caller keeps `getImage()` around between renders).
        // The allocation cost is dominated by the ensuing tile decoding, so we don't cache.
        offlineRenderPass = getOfflineRenderPass(
            size: size,
            clearColor: clearColor,
            outputMode: outputMode)
        return offlineRenderPass
    }

    public func getImage() -> MCPlatformImage? {
        guard let texture = self.offlineRenderPass?.colorAttachments[0].texture else {
            return nil
        }

        if let image = makeImageByReadingTexture(texture) {
            return image
        }

        let context = CIContext()
        if let cImg = CIImage(mtlTexture: texture, options: [.colorSpace: CGColorSpaceCreateDeviceRGB()]) {
            if let image = context.createCGImage(cImg, from: cImg.extent)?.toImage() {
                return image
            }
        }

        return nil
    }

    public func encodeDepthVisualization(
        commandBuffer: MTLCommandBuffer,
        outputMode: MapImageRenderOutputMode,
        logarithmicDepthEnabled: Bool
    ) throws {
        guard let colorTexture = offlineRenderPass?.colorAttachments[0].texture,
            let depthTexture = offlineRenderPass?.depthAttachment.texture
        else {
            throw MapImageRendererError.imageConversionFailed
        }
        let descriptor = MTLRenderPassDescriptor()
        descriptor.colorAttachments[0].texture = colorTexture
        descriptor.colorAttachments[0].loadAction = .dontCare
        descriptor.colorAttachments[0].storeAction = .store
        guard let encoder = commandBuffer.makeRenderCommandEncoder(descriptor: descriptor) else {
            throw MapImageRendererError.commandEncoderCreationFailed
        }
        encoder.setRenderPipelineState(try makeDepthVisualizationPipeline())
        encoder.setFragmentTexture(depthTexture, index: 0)
        let modeValue: UInt32
        switch outputMode {
            case .depthContours:
                // Mode 3 keeps contour extraction but uses the already-logarithmic
                // attachment directly instead of applying the legacy contrast twice.
                modeValue = logarithmicDepthEnabled ? 3 : 2
            case .depthLog:
                // Perspective 3D depth is already logarithmic. Retain the legacy contrast
                // transform only for conventional 2D and custom-projection depth.
                modeValue = logarithmicDepthEnabled ? 0 : 1
            case .color, .depth:
                modeValue = 0
        }
        var mode = modeValue
        encoder.setFragmentBytes(&mode, length: MemoryLayout<UInt32>.size, index: 0)
        encoder.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        encoder.endEncoding()
    }

    // MARK: - Private implementation details

    private func getOfflineRenderPass(
        size: CGSize,
        clearColor: MTLClearColor,
        outputMode: MapImageRenderOutputMode
    ) -> MTLRenderPassDescriptor? {
        guard let texture = makeTexture(size: size),
            let depthStencil = makeDepthStencilTexture(size: size)
        else { return nil }

        let passDescriptor = MTLRenderPassDescriptor()
        passDescriptor.colorAttachments[0].texture = texture
        passDescriptor.colorAttachments[0].loadAction = .clear
        passDescriptor.colorAttachments[0].storeAction = .store
        passDescriptor.colorAttachments[0].clearColor = clearColor
        // Stencil
        passDescriptor.stencilAttachment.texture = depthStencil
        passDescriptor.stencilAttachment.loadAction = .clear
        passDescriptor.stencilAttachment.storeAction = .dontCare
        passDescriptor.stencilAttachment.clearStencil = 0
        // Depth
        passDescriptor.depthAttachment.texture = depthStencil
        passDescriptor.depthAttachment.loadAction = .clear
        passDescriptor.depthAttachment.storeAction = outputMode.isDepthVisualization ? .store : .dontCare
        passDescriptor.depthAttachment.clearDepth = 1.0
        return passDescriptor
    }

    private func makeTexture(size: CGSize) -> MTLTexture? {
        let descriptor = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: .bgra8Unorm,
            width: Int(size.width),
            height: Int(size.height),
            mipmapped: false
        )
        descriptor.storageMode = .shared
        descriptor.usage = [.renderTarget, .shaderRead]
        return device.makeTexture(descriptor: descriptor)
    }

    private func makeImageByReadingTexture(_ texture: MTLTexture) -> MCPlatformImage? {
        let width = texture.width
        let height = texture.height
        guard width > 0, height > 0 else { return nil }

        let bytesPerPixel = 4
        let bytesPerRow = width * bytesPerPixel
        var pixels = [UInt8](repeating: 0, count: bytesPerRow * height)
        texture.getBytes(
            &pixels,
            bytesPerRow: bytesPerRow,
            from: MTLRegionMake2D(0, 0, width, height),
            mipmapLevel: 0)

        guard let provider = CGDataProvider(data: Data(pixels) as CFData) else {
            return nil
        }
        guard
            let cgImage = CGImage(
                width: width,
                height: height,
                bitsPerComponent: 8,
                bitsPerPixel: 32,
                bytesPerRow: bytesPerRow,
                space: CGColorSpaceCreateDeviceRGB(),
                bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedFirst.rawValue)
                    .union(.byteOrder32Little),
                provider: provider,
                decode: nil,
                shouldInterpolate: false,
                intent: .defaultIntent)
        else {
            return nil
        }

        return cgImage.toImage()
    }

    private func makeDepthStencilTexture(size: CGSize) -> MTLTexture? {
        let descriptor = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: MetalContext.depthPixelFormat,
            width: Int(size.width),
            height: Int(size.height),
            mipmapped: false
        )
        descriptor.storageMode = .private
        descriptor.usage = [.renderTarget, .shaderRead]
        return device.makeTexture(descriptor: descriptor)
    }

    private func makeDepthVisualizationPipeline() throws -> MTLRenderPipelineState {
        if let depthVisualizationPipeline {
            return depthVisualizationPipeline
        }
        let source = """
            #include <metal_stdlib>
            using namespace metal;

            struct DepthVisualizationVertexOut {
                float4 position [[position]];
                float2 uv;
            };

            vertex DepthVisualizationVertexOut depthVisualizationVertex(uint vertexID [[vertex_id]]) {
                constexpr float2 positions[3] = {
                    float2(-1.0, -1.0),
                    float2( 3.0, -1.0),
                    float2(-1.0,  3.0)
                };
                float2 position = positions[vertexID];
                DepthVisualizationVertexOut out;
                out.position = float4(position, 0.0, 1.0);
                out.uv = float2(position.x * 0.5 + 0.5, 1.0 - (position.y * 0.5 + 0.5));
                return out;
            }

            bool isValidDepth(float depth) {
                return depth < 0.999999;
            }

            float depthEdgeCore(depth2d<float> depthTexture,
                                sampler textureSampler,
                                float2 uv,
                                float2 texel) {
                float d00 = depthTexture.sample(textureSampler, uv + texel * float2(-1.0, -1.0));
                float d10 = depthTexture.sample(textureSampler, uv + texel * float2( 0.0, -1.0));
                float d20 = depthTexture.sample(textureSampler, uv + texel * float2( 1.0, -1.0));
                float d01 = depthTexture.sample(textureSampler, uv + texel * float2(-1.0,  0.0));
                float d11 = depthTexture.sample(textureSampler, uv);
                float d21 = depthTexture.sample(textureSampler, uv + texel * float2( 1.0,  0.0));
                float d02 = depthTexture.sample(textureSampler, uv + texel * float2(-1.0,  1.0));
                float d12 = depthTexture.sample(textureSampler, uv + texel * float2( 0.0,  1.0));
                float d22 = depthTexture.sample(textureSampler, uv + texel * float2( 1.0,  1.0));

                if (!(isValidDepth(d00) && isValidDepth(d10) && isValidDepth(d20) &&
                      isValidDepth(d01) && isValidDepth(d11) && isValidDepth(d21) &&
                      isValidDepth(d02) && isValidDepth(d12) && isValidDepth(d22))) {
                    return 0.0;
                }

                float gx = -d00 + d20 - 2.0 * d01 + 2.0 * d21 - d02 + d22;
                float gy = -d00 - 2.0 * d10 - d20 + d02 + 2.0 * d12 + d22;
                float gradient = length(float2(gx, gy));
                return pow(smoothstep(0.047, 0.099, gradient), 0.75);
            }

            float dilatedDepthEdgeCore(depth2d<float> depthTexture,
                                       sampler textureSampler,
                                       float2 uv,
                                       float2 texel) {
                float core = 0.0;
                for (int y = -2; y <= 2; ++y) {
                    for (int x = -2; x <= 2; ++x) {
                        core = max(core, depthEdgeCore(depthTexture, textureSampler, uv + texel * float2(x, y), texel));
                    }
                }
                return pow(core, 0.8);
            }

            fragment half4 depthVisualizationFragment(DepthVisualizationVertexOut in [[stage_in]],
                                                      depth2d<float> depthTexture [[texture(0)]],
                                                      constant uint &mode [[buffer(0)]]) {
                constexpr sampler textureSampler(coord::normalized, address::clamp_to_edge, filter::nearest);
                float depth = depthTexture.sample(textureSampler, in.uv);
                constexpr float invalidDepthShade = 0.62;
                float visualDepth = isValidDepth(depth) ? depth : invalidDepthShade;
                if (mode != 0) {
                    bool usesStoredLogDepth = mode == 3;
                    float reverseDepth = 1.0 - depth;
                    float reverseDepthContrast = clamp(log2(1.0 + reverseDepth * 200000.0) / log2(200001.0), 0.0, 1.0);
                    float contrast = usesStoredLogDepth
                        ? visualDepth
                        : (isValidDepth(depth) ? 1.0 - reverseDepthContrast : invalidDepthShade);
                    if (mode == 2 || mode == 3) {
                        float2 texel = 1.0 / float2(depthTexture.get_width(), depthTexture.get_height());
                        float core = depthEdgeCore(depthTexture, textureSampler, in.uv, texel);
                        float halo = dilatedDepthEdgeCore(depthTexture, textureSampler, in.uv, texel);
                        float shade = contrast;
                        shade = mix(shade, 1.0, halo * 0.38);
                        shade = mix(shade, 0.0, core * 0.96);
                        return half4(half3(half(clamp(shade, 0.0, 1.0))), half(1.0));
                    }
                    return half4(half3(half(contrast)), half(1.0));
                }
                return half4(half3(half(visualDepth)), half(1.0));
            }
            """
        let library = try device.makeLibrary(source: source, options: nil)
        guard let vertexFunction = library.makeFunction(name: "depthVisualizationVertex"),
            let fragmentFunction = library.makeFunction(name: "depthVisualizationFragment")
        else {
            throw MapImageRendererError.imageConversionFailed
        }
        let descriptor = MTLRenderPipelineDescriptor()
        descriptor.label = "Depth Visualization"
        descriptor.vertexFunction = vertexFunction
        descriptor.fragmentFunction = fragmentFunction
        descriptor.colorAttachments[0].pixelFormat = MetalContext.colorPixelFormat
        let pipeline = try device.makeRenderPipelineState(descriptor: descriptor)
        depthVisualizationPipeline = pipeline
        return pipeline
    }
}
