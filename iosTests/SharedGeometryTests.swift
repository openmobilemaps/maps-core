import Foundation
import MapCoreSharedModule
import Metal
import Testing

@testable import MapCore

struct SharedGeometryTests {
    @Test(arguments: [Int32(6), 7, 8, 9], [false, true])
    func softwareTerrainChoosesIndexWidthWithoutSplitting(factor: Int32, triangles: Bool) throws {
        let device = MetalContext.current.device
        let terrain = TerrainMeshBuffers()
        var vertices: [Float] = []
        for i in 0..<4 {
            let x = Float(0.1) + Float(i % 2) * 0.01
            let y = Float(-0.6) - Float(i / 2) * 0.01
            vertices += [sin(y) * cos(x), cos(y), -sin(x) * sin(y), 0, x, y, Float(i % 2), Float(i / 2), 0, 0, 0, 0]
        }
        let indices: [UInt16] = [0, 1, 2, 1, 3, 2]
        terrain.vertices = vertices.withUnsafeBytes { Data($0) }
        terrain.indices = triangles ? indices.withUnsafeBytes { Data($0) } : Data()
        terrain.setSubdivisionFactor(factor)
        #expect(terrain.prepare(device: device, hardware: false))
        #expect(terrain.softwareBuffers.count == 1)
        let batch = try #require(terrain.softwareBuffers.first)
        #expect(batch.firstPatch == 0)
        let subdivisions = 1 << factor
        let patches = (subdivisions / 32) * (subdivisions / 32) * (triangles ? 2 : 1)
        let indexElementSize = factor <= 7 ? 2 : 4
        #expect(batch.patchCount == patches)
        #expect(batch.indexElementSize == indexElementSize)
        #expect(batch.indicesPerPatch == (triangles ? 3072 : 6144))
        #expect(batch.indices.length == subdivisions * subdivisions * 6 * indexElementSize)
        let vertexCount = batch.vertices.length / 32
        let uploaded: [UInt32]
        if indexElementSize == 2 {
            uploaded = UnsafeBufferPointer(
                start: batch.indices.contents().assumingMemoryBound(to: UInt16.self),
                count: batch.indices.length / 2
            )
            .map(UInt32.init)
        } else {
            uploaded = Array(
                UnsafeBufferPointer(
                    start: batch.indices.contents().assumingMemoryBound(to: UInt32.self),
                    count: batch.indices.length / 4))
            #expect(vertexCount > Int(UInt16.max))
        }
        #expect(uploaded.max() == UInt32(vertexCount - 1))
        #expect(uploaded.allSatisfy { $0 < UInt32(vertexCount) })
        #expect(terrain.prepare(device: device, hardware: false))
        #expect(terrain.softwareBuffers.first?.indices === batch.indices)
        #expect(terrain.softwareBuffers.first?.vertices === batch.vertices)
    }

    @Test(arguments: [IndexedGeometry.Kind.line2d, .line3d, .polygon, .polygonPattern])
    func repeatedDrawsShareAndReleaseGeometry(kind: IndexedGeometry.Kind) throws {
        let context = MetalContext.current
        let floatsPerVertex = kind == .line2d ? 7 : kind == .line3d ? 9 : kind == .polygon ? 4 : 6
        let vertices = [Float](repeating: 0, count: 4 * floatsPerVertex)
        let indexWidth = kind == .line2d || kind == .line3d ? 4 : 2
        let indices = [UInt8](repeating: 0, count: 6 * indexWidth)
        let origin = MCVec3D(x: 0, y: 0, z: 0)
        let expectedBytes = vertices.count * 4 + indices.count

        func allocate() throws -> IndexedGeometry {
            try vertices.withUnsafeBytes { v in
                try indices.withUnsafeBytes { i in
                    try #require(
                        IndexedGeometry(
                            device: context.device,
                            vertices: MCSharedBytes(
                                address: Int64(Int(bitPattern: v.baseAddress)),
                                elementCount: Int32(vertices.count), bytesPerElement: 4),
                            indices: MCSharedBytes(
                                address: Int64(Int(bitPattern: i.baseAddress)),
                                elementCount: 6, bytesPerElement: Int32(indexWidth)),
                            origin: origin, kind: kind))
                }
            }
        }

        // Repeated load/unload must leave no retained tile geometry.
        for _ in 0..<3 {
            weak var releasedGeometry: IndexedGeometry?
            try autoreleasepool {
                let geometry = try allocate()
                releasedGeometry = geometry
                #expect(geometry.vertices.length + geometry.indices.length == expectedBytes)
                var draws: [BaseGraphicsObject] = []
                for _ in 0..<8 {
                    switch kind {
                        case .line2d, .line3d:
                            let draw = LineGroup2d(shader: LineGroupShader(), metalContext: context)
                            draw.setGeometry(geometry)
                            #expect((draw.getGeometry() as? IndexedGeometry)?.vertices === geometry.vertices)
                            #expect((draw.getGeometry() as? IndexedGeometry)?.indices === geometry.indices)
                            draws.append(draw)
                        case .polygon:
                            let draw = PolygonGroup2d(shader: PolygonGroupShader(isStriped: false), metalContext: context)
                            draw.setGeometry(geometry)
                            #expect(draw.getGeometry() === geometry)
                            draws.append(draw)
                        case .polygonPattern:
                            let draw = PolygonPatternGroup2d(shader: PolygonPatternGroupShader(fadeInPattern: false), metalContext: context)
                            draw.setGeometry(geometry)
                            #expect(draw.getGeometry() === geometry)
                            draws.append(draw)
                    }
                }
                let separate = try allocate()
                withExtendedLifetime(draws) {
                    #expect(separate.vertices !== geometry.vertices)
                    #expect(separate.indices !== geometry.indices)
                }
            }
            #expect(releasedGeometry == nil)
        }
    }

    @Test
    func sharedPolygonSurvivesReplacementAndReleaseOfAnotherDraw() throws {
        let context = MetalContext.current
        var first: PolygonGroup2d? = PolygonGroup2d(shader: PolygonGroupShader(isStriped: false), metalContext: context)
        let second = PolygonGroup2d(shader: PolygonGroupShader(isStriped: true), metalContext: context)
        let vertices: [Float] = [0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0]
        let indices: [UInt16] = [0, 1, 2]
        let origin = MCVec3D(x: 0, y: 0, z: 0)
        func upload() {
            vertices.withUnsafeBytes { v in
                indices.withUnsafeBytes { i in
                    first!
                        .setVertices(
                            MCSharedBytes(address: Int64(Int(bitPattern: v.baseAddress)), elementCount: Int32(vertices.count), bytesPerElement: 4),
                            indices: MCSharedBytes(address: Int64(Int(bitPattern: i.baseAddress)), elementCount: Int32(indices.count), bytesPerElement: 2),
                            origin: origin)
                }
            }
        }
        upload()
        weak var shared = first!.getGeometry() as? IndexedGeometry
        second.setGeometry(shared)
        #expect(first!.getGeometry() === second.getGeometry())
        #expect((shared?.vertices.length ?? 0) + (shared?.indices.length ?? 0) == 54)
        let buffer = try #require(shared?.vertices)
        upload()  // creates a new resource; the striped draw must keep its original geometry
        #expect(first!.getGeometry() !== second.getGeometry())
        first = nil
        #expect(shared != nil)
        #expect((second.getGeometry() as? IndexedGeometry)?.vertices === buffer)
        #expect(buffer.contents().assumingMemoryBound(to: Float.self)[4] == 1)
        second.setVertices(
            MCSharedBytes(address: 0, elementCount: 0, bytesPerElement: 4),
            indices: MCSharedBytes(address: 0, elementCount: 0, bytesPerElement: 2), origin: origin)
        #expect(shared == nil)
    }
}
