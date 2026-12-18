import MapCoreSharedModule
import Metal
import XCTest

@testable import MapCore

final class ImmutableBufferUploadTests: XCTestCase {
    func testFailedReplacementSuppressesUploadUntilRecovery() throws {
        let device = try device()
        var buffer: MTLBuffer?
        withBytes([1, 2, 3, 4]) { bytes in
            buffer.replaceWithNewBuffer(from: bytes, makeBuffer: device.makeBuffer(from:))
        }
        let previous = try XCTUnwrap(buffer)
        withBytes([5, 6, 7, 8]) { bytes in
            // Simulate a nonempty upload whose Metal allocation fails.
            buffer.replaceWithNewBuffer(from: bytes, makeBuffer: { _ in nil })
        }
        XCTAssertNil(buffer)
        XCTAssertEqual(contents(of: previous), [1, 2, 3, 4])
        withBytes([9, 10, 11, 12]) { bytes in
            buffer.replaceWithNewBuffer(from: bytes, makeBuffer: device.makeBuffer(from:))
        }
        XCTAssertFalse(buffer === previous)
        XCTAssertEqual(contents(of: try XCTUnwrap(buffer)), [9, 10, 11, 12])
        XCTAssertEqual(contents(of: previous), [1, 2, 3, 4])
    }

    func testFailedGrowthSuppressesUploadUntilRecovery() throws {
        let device = try device()
        var buffer: MTLBuffer?
        withBytes([1, 2, 3, 4]) { bytes in
            buffer.replaceWithNewBuffer(from: bytes, makeBuffer: device.makeBuffer(from:))
        }
        let previous = try XCTUnwrap(buffer)
        withBytes([5, 6, 7, 8, 9, 10, 11, 12]) { bytes in
            buffer.replaceWithNewBuffer(from: bytes, makeBuffer: { _ in nil })
            XCTAssertNil(buffer, "A larger instance count must never read an undersized buffer")
            XCTAssertEqual(contents(of: previous), [1, 2, 3, 4], "Already encoded frames retain valid data")
            buffer.replaceWithNewBuffer(from: bytes, makeBuffer: device.makeBuffer(from:))
        }
        XCTAssertEqual(contents(of: try XCTUnwrap(buffer)), [5, 6, 7, 8, 9, 10, 11, 12])
    }

    func testFailedShrinkSuppressesUpload() throws {
        let device = try device()
        var buffer: MTLBuffer?
        withBytes([1, 2, 3, 4]) { bytes in
            buffer.replaceWithNewBuffer(from: bytes, makeBuffer: device.makeBuffer(from:))
        }
        let previous = try XCTUnwrap(buffer)
        withBytes([5, 6]) { bytes in
            buffer.replaceWithNewBuffer(from: bytes, makeBuffer: { _ in nil })
        }
        XCTAssertNil(buffer)
        XCTAssertEqual(contents(of: previous), [1, 2, 3, 4])
    }

    func testFailedInitialAllocationRemainsEmptyAndCanRecover() throws {
        let device = try device()
        var buffer: MTLBuffer?
        withBytes([1, 2, 3, 4]) { bytes in
            buffer.replaceWithNewBuffer(from: bytes, makeBuffer: { _ in nil })
            XCTAssertNil(buffer)
            buffer.replaceWithNewBuffer(from: bytes, makeBuffer: device.makeBuffer(from:))
        }
        XCTAssertEqual(contents(of: try XCTUnwrap(buffer)), [1, 2, 3, 4])
    }

    func testEmptyUploadClearsWithoutAllocating() throws {
        let device = try device()
        var buffer: MTLBuffer? = device.makeBuffer(length: 4, options: .storageModeShared)
        XCTAssertNotNil(buffer)
        buffer.replaceWithNewBuffer(
            from: MCSharedBytes(address: 0, elementCount: 0, bytesPerElement: 1),
            makeBuffer: { _ in
                XCTFail("An empty upload must not allocate")
                return nil
            })
        XCTAssertNil(buffer)
    }

    func testFailedFieldCannotMixInstanceBufferGenerations() throws {
        let device = try device()
        // Positions, reference positions, scales, rotations, alphas and styles
        // are uploaded separately. A failure in any field must stay visible to
        // the draw guard even when every later field succeeds.
        for replacementCount in [2, 4, 8] {
            for failedField in 0..<6 {
                var fields = [MTLBuffer?](repeating: nil, count: 6)
                for field in fields.indices {
                    withBytes([1, 2, 3, 4]) { bytes in
                        fields[field].replaceWithNewBuffer(from: bytes, makeBuffer: device.makeBuffer(from:))
                    }
                }
                let encodedFields = try fields.map { try XCTUnwrap($0) }
                let replacement = [UInt8](repeating: 7, count: replacementCount)
                for field in fields.indices {
                    withBytes(replacement) { bytes in
                        fields[field]
                            .replaceWithNewBuffer(
                                from: bytes,
                                makeBuffer: { field == failedField ? nil : device.makeBuffer(from: $0) })
                    }
                }
                XCTAssertNil(fields[failedField], "Later successful setters cannot make a failed generation drawable")
                for field in fields.indices where field != failedField {
                    XCTAssertEqual(contents(of: try XCTUnwrap(fields[field])), replacement)
                }
                // A complete later upload recovers, while already encoded
                // commands still own immutable data from the previous frame.
                for field in fields.indices {
                    withBytes(replacement) { bytes in
                        fields[field].replaceWithNewBuffer(from: bytes, makeBuffer: device.makeBuffer(from:))
                    }
                    XCTAssertEqual(contents(of: try XCTUnwrap(fields[field])), replacement)
                    XCTAssertEqual(contents(of: encodedFields[field]), [1, 2, 3, 4])
                }
            }
        }
    }

    private func device() throws -> MTLDevice {
        guard let device = MTLCreateSystemDefaultDevice() else { throw XCTSkip("Metal device required") }
        return device
    }

    private func withBytes(_ values: [UInt8], _ body: (MCSharedBytes) -> Void) {
        values.withUnsafeBytes { raw in
            body(MCSharedBytes(address: Int64(Int(bitPattern: raw.baseAddress)), elementCount: Int32(values.count), bytesPerElement: 1))
        }
    }

    private func contents(of buffer: MTLBuffer) -> [UInt8] {
        Array(UnsafeBufferPointer(start: buffer.contents().assumingMemoryBound(to: UInt8.self), count: buffer.length))
    }
}
