import Foundation
import Metal
import Testing
import simd

#if os(macOS)
    struct VerticalLineShaderTests {
        @Test
        func verticalAnchorsAndRoundCapFadeHeightMatchTheProductionVertexShader() throws {
            let dir = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
                .appendingPathComponent("ios/graphics/Shader/Metal")
            var source = try String(contentsOf: dir.appendingPathComponent("LineShader.metal"), encoding: .utf8)
            source = source.replacingOccurrences(of: "#include \"DataStructures.metal\"", with: try String(contentsOf: dir.appendingPathComponent("DataStructures.metal"), encoding: .utf8))
            let begin = source.range(of: "vertex LineVertexOut\nunitSphereLineGroupVertexShader")!.lowerBound
            let end = source.range(of: "vertex LineVertexOut\nlineGroupVertexShader", range: begin..<source.endIndex)!.lowerBound
            // Capture the production vertex output without changing its position math.
            var body = String(source[begin..<end]).replacingOccurrences(of: "vertex LineVertexOut", with: "vertex void")
            body = body.replacingOccurrences(of: "constant float4x4 &vpMatrix", with: "device float4 *captured [[buffer(10)]], uint captureId [[vertex_id]], constant float4x4 &vpMatrix")
            body = body.replacingOccurrences(
                of: "    return out;",
                with: """
                    captured[captureId * 2] = out.position;
                    captured[captureId * 2 + 1] = float4(out.lineSide, out.verticalFadeHeight, 0.0, 0.0);
                    return;
                    """)
            source.replaceSubrange(begin..<end, with: body)
            let device = try #require(MTLCreateSystemDefaultDevice())
            let queue = try #require(device.makeCommandQueue())
            let library = try device.makeLibrary(source: source, options: nil)
            let desc = MTLRenderPipelineDescriptor()
            desc.vertexFunction = library.makeFunction(name: "unitSphereLineGroupVertexShader")
            desc.isRasterizationEnabled = false
            desc.colorAttachments[0].pixelFormat = .rgba8Unorm
            let vd = MTLVertexDescriptor()
            let formats: [MTLVertexFormat] = [.float3, .uint3, .float, .float, .float]
            let offsets = [0, 12, 24, 28, 32]
            for i in 0..<5 {
                vd.attributes[i].format = formats[i]
                vd.attributes[i].offset = offsets[i]
                vd.attributes[i].bufferIndex = 0
            }
            vd.layouts[0].stride = 36
            desc.vertexDescriptor = vd
            let pipeline = try device.makeRenderPipelineState(descriptor: desc)
            let textureDesc = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: 1, height: 1, mipmapped: false)
            textureDesc.usage = [.renderTarget]
            let target = device.makeTexture(descriptor: textureDesc)!
            let pass = MTLRenderPassDescriptor()
            pass.colorAttachments[0].texture = target
            pass.colorAttachments[0].loadAction = .clear
            pass.colorAttachments[0].storeAction = .dontCare
            for anchor: Float in [-1, 0, 0.4, 1, 1.7] {
                for terrain in [false, true] {
                    // At the join, the strip and round cap share the same positions.
                    // The cap encodes both rim vertices with coverage side +1.
                    let heights: [Float] = [-1, 1, -1, 1]
                    let sides: [Float] = [-1, 1, 1, 1]
                    var vertices = [UInt32]()
                    for (height, side) in zip(heights, sides) {
                        let packed = UInt32(UInt16(bitPattern: Int16((height * 32767 / 2).rounded())))
                        vertices += [0, 0, 0, packed, 0, UInt32(UInt16(bitPattern: -16384)) << 16, 0, 0, side.bitPattern]
                    }
                    let input = device.makeBuffer(bytes: vertices, length: vertices.count * 4)!
                    // Production Metal ABI: 23 half fields, 2 unaligned floats, 3 half fields.
                    var style = Data(count: 60)
                    func putHalf(_ index: Int, _ value: Float) {
                        var bits = Float16(value).bitPattern
                        withUnsafeBytes(of: &bits) { style.replaceSubrange(index * 2..<index * 2 + 2, with: $0) }
                    }
                    putHalf(0, 10)
                    putHalf(27, 1)
                    putHalf(28, anchor)
                    let styling = style.withUnsafeBytes { device.makeBuffer(bytes: $0.baseAddress!, length: style.count)! }
                    let captured = device.makeBuffer(length: 2 * heights.count * MemoryLayout<SIMD4<Float>>.stride, options: .storageModeShared)!
                    let cmd = queue.makeCommandBuffer()!
                    let encoder = cmd.makeRenderCommandEncoder(descriptor: pass)!
                    encoder.setRenderPipelineState(pipeline)
                    encoder.setVertexBuffer(input, offset: 0, index: 0)
                    encoder.setVertexBuffer(styling, offset: 0, index: 3)
                    encoder.setVertexBuffer(captured, offset: 0, index: 10)
                    var matrix = matrix_identity_float4x4
                    var scale: Float = 0.02
                    var zero = SIMD4<Float>.zero
                    var origin = SIMD4<Float>(1, 0, 0, 0)
                    var displacement = SIMD4<Float>(terrain ? 1 : 0, -0.02, 0, 0)
                    var viewport = SIMD2<Float>(100, 100)
                    var draped = terrain
                    encoder.setVertexBytes(&matrix, length: 64, index: 20)
                    encoder.setVertexBytes(&scale, length: 4, index: 22)
                    encoder.setVertexBytes(&zero, length: 16, index: 4)
                    encoder.setVertexBytes(&origin, length: 16, index: 5)
                    encoder.setVertexBytes(&displacement, length: 16, index: 6)
                    encoder.setVertexBytes(&viewport, length: 8, index: 8)
                    encoder.setVertexBytes(&draped, length: 1, index: 9)
                    let field = [UInt32](repeating: 0, count: 52)
                    field.withUnsafeBytes { encoder.setVertexBytes($0.baseAddress!, length: $0.count, index: 25) }
                    encoder.drawPrimitives(type: .point, vertexStart: 0, vertexCount: heights.count)
                    encoder.endEncoding()
                    cmd.commit()
                    cmd.waitUntilCompleted()
                    if let error = cmd.error { throw error }
                    let result = captured.contents().bindMemory(to: SIMD4<Float>.self, capacity: 2 * heights.count)
                    let stripBottom = result[0]
                    let stripTop = result[2]
                    #expect(result[4] == stripBottom)
                    #expect(result[6] == stripTop)
                    // The signed fade varies identically on both sides of the seam,
                    // while radial coverage stays positive at the round cap's rim.
                    for i in heights.indices {
                        let coverageAndFadeHeight = result[2 * i + 1]
                        #expect(coverageAndFadeHeight.x == sides[i])
                        #expect(abs(coverageAndFadeHeight.y - heights[i]) < 0.0001)
                    }
                    let width: Float = 0.1
                    // Use the visible midline to remove the symmetric AA extension.
                    let mid = (stripBottom + stripTop) / 2
                    let expected: Float = (terrain ? 0.02 : 0) - Float(Float16(anchor)) * width
                    #expect(abs(mid.x - expected) < 0.0001, "anchor \(anchor), terrain \(terrain): \(mid) vs \(expected)")
                    #expect(abs(stripBottom.y) < 0.00001 && abs(stripBottom.z) < 0.00001)
                    #expect(stripTop.x - stripBottom.x > 0.19, "Vertical width was projected back onto terrain")
                }
            }

        }
    }
#endif
