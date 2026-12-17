import Metal
import XCTest

@testable import MapCore

final class Quad2dIndexBuffersTests: XCTestCase {
    func testLevelsZeroThroughSixReuseUploadedBuffers() throws {
        let device = try device()
        let cache = Quad2dIndexBuffers(device: device)
        var totalBytes = 0
        for subdivision: Int32 in 0...6 {
            let first = try XCTUnwrap(cache.buffer(subdivision: subdivision))
            let second = try XCTUnwrap(cache.buffer(subdivision: subdivision))
            XCTAssertTrue(first === second)
            let expected = Quad2dGeometry.indices(subdivision: subdivision)
            XCTAssertEqual(first.length, expected.count * MemoryLayout<UInt16>.stride)
            XCTAssertEqual(contents(first), expected)
            totalBytes += first.length
        }
        XCTAssertEqual(totalBytes, 65_532)
    }

    func testLevelSevenUsesPrivateBuffersAndLeavesSharedIndicesIntact() throws {
        let device = try device()
        let cache = Quad2dIndexBuffers(device: device)
        let shared = try XCTUnwrap(cache.buffer(subdivision: 6))
        let original = contents(shared)
        let first = try XCTUnwrap(cache.buffer(subdivision: 7))
        let second = try XCTUnwrap(cache.buffer(subdivision: 7))
        XCTAssertFalse(first === second)
        XCTAssertFalse(first === shared)
        XCTAssertEqual(contents(first), Quad2dGeometry.indices(subdivision: 7))
        XCTAssertEqual(contents(second), contents(first))
        XCTAssertTrue(cache.buffer(subdivision: 6) === shared)
        XCTAssertEqual(contents(shared), original)
    }

    func testSeparateContextsOwnSeparateBuffers() throws {
        let device = try device()
        let first = Quad2dIndexBuffers(device: device)
        let second = Quad2dIndexBuffers(device: device)
        let a = try XCTUnwrap(first.buffer(subdivision: 4))
        let b = try XCTUnwrap(second.buffer(subdivision: 4))
        XCTAssertFalse(a === b)
        XCTAssertEqual(contents(a), contents(b))
    }

    private func device() throws -> MTLDevice {
        guard let device = MTLCreateSystemDefaultDevice() else { throw XCTSkip("Metal is unavailable") }
        return device
    }

    private func contents(_ buffer: MTLBuffer) -> [UInt16] {
        Array(UnsafeBufferPointer(start: buffer.contents().assumingMemoryBound(to: UInt16.self), count: buffer.length / MemoryLayout<UInt16>.stride))
    }
}
