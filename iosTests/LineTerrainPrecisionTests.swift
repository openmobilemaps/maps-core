import Foundation
import Metal
import Testing
import simd

#if os(macOS)
    struct LineTerrainPrecisionTests {
        private struct Stroke {
            var base: SIMD4<Float>
            var offset: SIMD4<Float>
            var extrusion: SIMD4<Float>
        }

        @Test
        func narrowFlatTerrainStrokesWithGpuPrecision() throws {
            let device = try #require(MTLCreateSystemDefaultDevice())
            let queue = try #require(device.makeCommandQueue())
            let root = URL(fileURLWithPath: #filePath).resolvingSymlinksInPath().deletingLastPathComponent().deletingLastPathComponent()
            let shaders = [
                ("Metal", "ios/graphics/Shader/Metal/LineShader.metal", "float3"),
                ("OpenGL", "android/src/main/cpp/graphics/shader/ColorLineGroup2dShaderOpenGl.cpp", "vec3"),
            ]
            let radius = 6_378_137.0
            var strokes: [Stroke] = []
            for latitude in [-80.0, -46, -20, 0, 20, 46, 80] {
                for longitude in [-125.0, -85, -7, 7, 85, 125] {
                    let lat = latitude * .pi / 180
                    let lon = longitude * .pi / 180
                    let up = SIMD3(cos(lat) * cos(lon), sin(lat), cos(lat) * sin(lon))
                    let east = SIMD3(-sin(lon), 0, cos(lon))
                    let north = simd_cross(up, east)
                    for tangent in [east, north] {
                        for meters in [0.05, 0.25, 1.0, 10.0] {
                            for side in [-1.0, 1.0] {
                                for offset in [-2.0, 0, 2] {
                                    func packed(_ value: SIMD3<Double>) -> SIMD4<Float> {
                                        SIMD4(Float(value.x), Float(value.y), Float(value.z), 0)
                                    }
                                    strokes.append(
                                        Stroke(
                                            base: packed(up), offset: packed(east * (offset / radius)),
                                            extrusion: packed(tangent * (side * meters / radius))))
                                }
                            }
                        }
                    }
                }
            }
            for (backend, path, vectorType) in shaders {
                let text = try String(contentsOf: root.appendingPathComponent(path), encoding: .utf8)
                let start = try #require(text.range(of: "\(vectorType) lineTerrainOffset("))
                let body = try #require(text.range(of: "{", range: start.upperBound..<text.endIndex))
                let terrain = try #require(text.range(of: "+ sphereElevationOffset", range: body.upperBound..<text.endIndex))
                // Compile the actual sphere calculation from each production shader.
                // Omit the height sample to isolate flat terrain at zero elevation.
                let math = text[body.upperBound..<terrain.lowerBound].replacingOccurrences(of: "vec3", with: "float3")
                let source = """
                    #include <metal_stdlib>
                    using namespace metal;
                    float3 sphereOffset(float3 base, float3 extrusion) {
                    \(math);
                    }
                    struct Stroke { float4 base; float4 offset; float4 extrusion; };
                    kernel void measure(const device Stroke *strokes [[buffer(0)]],
                                        device float4 *results [[buffer(1)]],
                                        uint i [[thread_position_in_grid]]) {
                        Stroke s = strokes[i];
                        float3 center = sphereOffset(s.base.xyz, s.offset.xyz);
                        float3 point = sphereOffset(s.base.xyz, s.offset.xyz + s.extrusion.xyz);
                        float3 delta = point - center;
                        float scale = min(1.0f, length(s.extrusion.xyz) / length(delta));
                        results[i] = float4(delta * scale, scale);
                    }
                    """
                for fastMath in [false, true] {
                    let options = MTLCompileOptions()
                    options.fastMathEnabled = fastMath
                    let library = try device.makeLibrary(source: source, options: options)
                    let pipeline = try device.makeComputePipelineState(function: #require(library.makeFunction(name: "measure")))
                    let input = try #require(
                        strokes.withUnsafeBytes { device.makeBuffer(bytes: $0.baseAddress!, length: $0.count, options: .storageModeShared) })
                    let output = try #require(
                        device.makeBuffer(length: strokes.count * MemoryLayout<SIMD4<Float>>.stride, options: .storageModeShared))
                    let command = try #require(queue.makeCommandBuffer())
                    let encoder = try #require(command.makeComputeCommandEncoder())
                    encoder.setComputePipelineState(pipeline)
                    encoder.setBuffer(input, offset: 0, index: 0)
                    encoder.setBuffer(output, offset: 0, index: 1)
                    encoder.dispatchThreads(
                        MTLSize(width: strokes.count, height: 1, depth: 1),
                        threadsPerThreadgroup: MTLSize(width: pipeline.threadExecutionWidth, height: 1, depth: 1))
                    encoder.endEncoding()
                    command.commit()
                    command.waitUntilCompleted()
                    #expect(command.status == .completed, "\(command.error?.localizedDescription ?? "")")
                    let results = output.contents().assumingMemoryBound(to: SIMD4<Float>.self)
                    var maxError = 0.0
                    var worstCase = 0
                    for (i, stroke) in strokes.enumerated() {
                        func precise(_ value: SIMD4<Float>) -> SIMD3<Double> {
                            SIMD3(Double(value.x), Double(value.y), Double(value.z))
                        }
                        let base = precise(stroke.base)
                        let offset = precise(stroke.offset)
                        let extrusion = precise(stroke.extrusion)
                        func surface(_ delta: SIMD3<Double>) -> SIMD3<Double> {
                            simd_normalize(base + delta) * simd_length(base)
                        }
                        let expected = surface(offset + extrusion) - surface(offset)
                        let scale = min(1.0, simd_length(extrusion) / simd_length(expected))
                        let actual = precise(results[i])
                        let error = simd_length(actual - expected * scale) * radius
                        if !error.isFinite || error > maxError {
                            maxError = error.isFinite ? error : .infinity
                            worstCase = i
                        }
                    }
                    #expect(
                        maxError < 0.001,
                        "\(backend), fast math \(fastMath), case \(worstCase): maximum error \(maxError) m; stroke \(strokes[worstCase])")
                }
            }
        }
    }
#endif
