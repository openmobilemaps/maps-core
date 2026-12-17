import Foundation
import MapCoreSharedModule
import Metal
import XCTest
import simd

@testable import MapCore

final class TerrainPatchCullingTests: XCTestCase {
    func testTriangleAndQuadPatchesOutsideTheViewAreRemoved() throws {
        for triangles in [false, true] {
            let mesh = try mesh(triangles: triangles)
            let total = mesh.getFactors().count / 24
            mesh.setDisplacementBound(0)
            let selected = visible(mesh)
            XCTAssertGreaterThan(selected.count, 0)
            XCTAssertLessThan(selected.count, total / 2)
            XCTAssertEqual(selected, selected.sorted())
            mesh.setDisplacementBound(-1)
            XCTAssertEqual(visible(mesh).count, total, "Unknown bounds must disable culling")
            mesh.setDisplacementBound(.nan)
            XCTAssertEqual(visible(mesh).count, total)
        }
    }

    func testDisplacementChangesInvalidateCachedVisibility() throws {
        let mesh = try mesh()
        mesh.setDisplacementBound(0)
        let flat = visible(mesh)
        mesh.setDisplacementBound(0.002)
        let displaced = visible(mesh)
        XCTAssertGreaterThan(displaced.count, flat.count)
        XCTAssertTrue(Set(flat).isSubset(of: Set(displaced)))
        mesh.setDisplacementBound(0)
        XCTAssertEqual(visible(mesh), flat)
    }

    func testVisibleElevatedSamplesAreNeverCulled() throws {
        for triangles in [false, true] {
            let mesh = try mesh(triangles: triangles)
            mesh.setDisplacementBound(0.0005)
            let selected = Set(visible(mesh))
            let vertices = mesh.getVertices()
            let count = triangles ? 3 : 4
            vertices.withUnsafeBytes { raw in
                func frame(_ vertex: Int) -> SIMD2<Double> {
                    SIMD2(
                        Double(raw.loadUnaligned(fromByteOffset: vertex * 48 + 16, as: Float.self)),
                        Double(raw.loadUnaligned(fromByteOffset: vertex * 48 + 20, as: Float.self)))
                }
                for patch in 0..<(vertices.count / (count * 48)) {
                    for height in [-0.0005, 0, 0.0005] {
                        // Sample the patch interior as well as its control vertices.
                        let points = (0..<count).map { frame(patch * count + $0) }
                        for coordinate in points + [points.reduce(.zero, +) / Double(count)] {
                            let world = SIMD3(sin(coordinate.y) * cos(coordinate.x), cos(coordinate.y), -sin(coordinate.x) * sin(coordinate.y)) * (1 + height)
                            let relative = world - SIMD3<Double>(1, 0, 0)
                            let w = 0.001 - relative.x
                            if w > 0, abs(relative.y) <= w, abs(relative.z) <= w {
                                XCTAssertTrue(selected.contains(UInt32(patch)), "Visible terrain sample lost from patch \(patch)")
                            }
                        }
                    }
                }
            }
        }
    }

    func testLogarithmicDepthDoesNotUseConventionalNearAndFarPlanes() throws {
        let mesh = try mesh()
        mesh.setDisplacementBound(0)
        let selected = visible(mesh)
        XCTAssertEqual(visible(mesh, depth: -10_000), selected)
        XCTAssertEqual(visible(mesh, depth: 10_000), selected)
        XCTAssertTrue(visible(mesh, distance: -0.001).isEmpty)
    }

    func testSharedHeightBoundIncludesOffsetsAndResetsWhenFieldIsRemoved() throws {
        try XCTSkipIf(MTLCreateSystemDefaultDevice() == nil, "Requires a Metal device")
        let context = RenderingContext()
        let descriptor = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rg32Float, width: 1, height: 1, mipmapped: false)
        let holder = TextureHolder(try XCTUnwrap(MetalContext.current.device.makeTexture(descriptor: descriptor)))
        context.setTerrainHeightField([holder], windows: [MCRectD(x: 0, y: 0, width: 1, height: -1)], maximumHeight: 0.002)
        XCTAssertEqual(context.terrainDisplacementBound(enabled: true, heightOffset: -0.001), 0.003, accuracy: 0.000001)
        XCTAssertEqual(context.terrainDisplacementBound(enabled: false, heightOffset: -0.001), 0)
        context.setTerrainHeightField([holder], windows: [MCRectD(x: 0, y: 0, width: 1, height: -1)], maximumHeight: -1)
        XCTAssertEqual(context.terrainDisplacementBound(enabled: true, heightOffset: 0), -1)
        context.setTerrainHeightField([], windows: [], maximumHeight: 0)
        XCTAssertEqual(context.terrainDisplacementBound(enabled: true, heightOffset: -0.001), 0.001)
    }

    private func mesh(triangles: Bool = false) throws -> MCTerrainMeshInterface {
        let corners: [(Float, Float, Float, Float)] = [
            (-0.004, .pi / 2 - 0.004, 0, 0), (0.004, .pi / 2 - 0.004, 1, 0),
            (-0.004, .pi / 2 + 0.004, 0, 1), (0.004, .pi / 2 + 0.004, 1, 1),
        ]
        var input: [Float] = []
        for (x, y, u, v) in corners {
            let positionX = sin(y) * cos(x) - 1
            let positionZ = -sin(x) * sin(y)
            input += [positionX, cos(y), positionZ, 0, x, y, u, v, 0, 0, 0, 0]
        }
        let indices = triangles ? [UInt16(0), 1, 2, 1, 3, 2].withUnsafeBytes { Data($0) } : Data()
        return try XCTUnwrap(MCTerrainMeshInterface.create(input.withUnsafeBytes { Data($0) }, indices: indices, origin: MCVec3D(x: 1, y: 0, z: 0), webMercator: false, subdivisions: 512, patchSubdivisions: 32))
    }

    private func visible(_ mesh: MCTerrainMeshInterface, distance: Float = 0.001, depth: Float = 0) -> [UInt32] {
        var vp = simd_float4x4(columns: (SIMD4(0, 0, 0, -1), SIMD4(1, 0, 0, 0), SIMD4(0, 1, 0, 0), SIMD4(0, 0, depth, distance)))
        var model = matrix_identity_float4x4
        let data = mesh.visiblePatches(withUnsafeBytes(of: &vp) { Data($0) }, model: withUnsafeBytes(of: &model) { Data($0) }, renderOrigin: MCVec3D(x: 1, y: 0, z: 0))
        return data.withUnsafeBytes { raw in (0..<(data.count / 4)).map { raw.loadUnaligned(fromByteOffset: $0 * 4, as: UInt32.self) } }
    }
}
