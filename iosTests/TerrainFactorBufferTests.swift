import Foundation
import MapCoreSharedModule
import Metal
import XCTest

@testable import MapCore

final class TerrainFactorBufferTests: XCTestCase {
    func testSparsePatchesRetainTheirOwnFixedSurfaceAndSkirtFactors() throws {
        let terrain = try terrain(skirt: true)
        let device = MetalContext.current.device
        let original = try XCTUnwrap(terrain.factorBuffer)
        let bytes = Data(bytes: original.contents(), count: original.length)
        let count = original.length / 8
        XCTAssertNotEqual(bytes.subdata(in: 0..<8), bytes.subdata(in: (count - 1) * 8..<count * 8))
        let patches = [UInt32(2), UInt32(count / 2), UInt32(count - 1)]
        let selected = try XCTUnwrap(terrain.visibleFactorsBuffer(for: patches.withUnsafeBytes { Data($0) }, device: device))
        var expected = Data()
        for patch in patches { expected.append(bytes.subdata(in: Int(patch) * 8..<(Int(patch) + 1) * 8)) }
        XCTAssertEqual(Data(bytes: selected.contents(), count: selected.length), expected)
        XCTAssertNil(terrain.visibleFactorsBuffer(for: [UInt32(count)].withUnsafeBytes { Data($0) }, device: device))
    }

    func testChangingSelectionDoesNotOverwriteSubmittedFactors() throws {
        let terrain = try terrain(skirt: true)
        let device = MetalContext.current.device
        let firstIDs = [UInt32(1), 3].withUnsafeBytes { Data($0) }
        let secondIDs = [UInt32(260), 270].withUnsafeBytes { Data($0) }
        let first = try XCTUnwrap(terrain.visibleFactorsBuffer(for: firstIDs, device: device))
        let submitted = Data(bytes: first.contents(), count: first.length)
        let second = try XCTUnwrap(terrain.visibleFactorsBuffer(for: secondIDs, device: device))
        XCTAssertFalse(first === second)
        XCTAssertEqual(Data(bytes: first.contents(), count: first.length), submitted)
        XCTAssertTrue(second === terrain.visibleFactorsBuffer(for: secondIDs, device: device))
    }

    func testUniformQuadFactorsReuseTheOriginalBuffer() throws {
        let terrain = try terrain(skirt: false)
        let original = try XCTUnwrap(terrain.factorBuffer)
        let selected = terrain.visibleFactorsBuffer(for: [UInt32(5), 19].withUnsafeBytes { Data($0) }, device: MetalContext.current.device)
        XCTAssertTrue(original === selected)
    }

    private func terrain(skirt: Bool) throws -> TerrainMeshBuffers {
        try XCTSkipIf(MTLCreateSystemDefaultDevice() == nil, "Requires a Metal device")
        let terrain = TerrainMeshBuffers()
        terrain.origin = MCVec3D(x: 1, y: 0, z: 0)
        let corners: [(Float, Float, Float, Float)] = [
            (-0.001, .pi / 2 - 0.001, 0, 0), (0.001, .pi / 2 - 0.001, 1, 0),
            (-0.001, .pi / 2 + 0.001, 0, 1), (0.001, .pi / 2 + 0.001, 1, 1),
        ]
        var vertices: [Float] = []
        for (x, y, u, v) in corners {
            let positionX = sin(y) * cos(x) - 1
            let positionZ = -sin(x) * sin(y)
            vertices += [positionX, cos(y), positionZ, 0, x, y, u, v, 0, 0, 0, 0]
        }
        if skirt {
            var bottom = Array(vertices[12..<24])
            bottom[8] = 0.001
            vertices += bottom
            terrain.indices = [UInt16(0), 1, 2, 0, 1, 4].withUnsafeBytes { Data($0) }
        }
        terrain.vertices = vertices.withUnsafeBytes { Data($0) }
        terrain.setSubdivisionFactor(9)
        XCTAssertTrue(terrain.prepare(device: MetalContext.current.device))
        return terrain
    }
}
