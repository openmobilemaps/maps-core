import Foundation
import Metal
import Testing

#if os(macOS)
    struct VerticalLineFadeTests {
        @Test
        func productionFadeMathMatchesAcrossBackends() throws {
            let device = try #require(MTLCreateSystemDefaultDevice())
            let queue = try #require(device.makeCommandQueue())
            let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
            for path in ["ios/graphics/Shader/Metal/LineShader.metal", "android/src/main/cpp/graphics/shader/ColorLineGroup2dShaderOpenGl.cpp"] {
                let source = try String(contentsOf: root.appendingPathComponent(path), encoding: .utf8)
                let start = try #require(source.range(of: "float lineVerticalFadeAlpha("))
                let end = try #require(source.range(of: "\n}", range: start.upperBound..<source.endIndex))
                let helper = source[start.lowerBound..<end.upperBound]
                // Compile the actual helper from each backend. Its scalar GLSL
                // operations have the same spelling and meaning in Metal.
                let library = try device.makeLibrary(
                    source: """
                        #include <metal_stdlib>
                        using namespace metal;
                        \(helper)
                        kernel void checkFade(device float *values [[buffer(0)]], uint i [[thread_position_in_grid]]) {
                            const float height = float(i % 5) / 4.0;
                            const float fade = float(i / 5) / 2.0;
                            values[i] = lineVerticalFadeAlpha((height * 2.0 - 1.0) / 1.05, 40.0, 1.0, fade);
                        }
                        """, options: nil)
                let pipeline = try device.makeComputePipelineState(function: try #require(library.makeFunction(name: "checkFade")))
                let result = try #require(device.makeBuffer(length: 15 * MemoryLayout<Float>.stride, options: .storageModeShared))
                let command = try #require(queue.makeCommandBuffer())
                let encoder = try #require(command.makeComputeCommandEncoder())
                encoder.setComputePipelineState(pipeline)
                encoder.setBuffer(result, offset: 0, index: 0)
                encoder.dispatchThreads(MTLSize(width: 15, height: 1, depth: 1), threadsPerThreadgroup: MTLSize(width: 15, height: 1, depth: 1))
                encoder.endEncoding()
                command.commit()
                command.waitUntilCompleted()
                if let error = command.error { throw error }
                let values = result.contents().bindMemory(to: Float.self, capacity: 15)
                let profile: [Float] = [1, 0.5625, 0.25, 0.0625, 0]
                for i in 0..<15 {
                    let strength = Float(i / 5) / 2
                    let expected = 1 - strength + strength * profile[i % 5]
                    #expect(abs(values[i] - expected) < 0.00001)
                }
            }
        }
    }
#endif
