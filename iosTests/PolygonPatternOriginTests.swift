import XCTest

@testable import MapCore

final class PolygonPatternOriginTests: XCTestCase {
    func testRectangularSideProjectionKeepsPhaseAcrossTileOrigins() {
        let scale = SIMD2<Float>(0.003, 0.005)
        let size = SIMD2<Double>(13, 29)
        let originA = SIMD2<Double>(1, -0.9)
        let originB = SIMD2<Double>(1, -0.7)
        let a = PolygonPatternGroup2d.patternOrigin(origin: originA, pixelSize: size, scalingFactor: scale)
        let b = PolygonPatternGroup2d.patternOrigin(origin: originB, pixelSize: size, scalingFactor: scale)
        let boundary = originB.y
        let uA = (boundary - originA.y + Double(a.z)) / Double(scale.x)
        let uB = Double(b.z) / Double(scale.x)
        XCTAssertEqual(wrapped(uA, period: size.x), wrapped(uB, period: size.x), accuracy: 0.00001)
        // The original horizontal projection must retain its own height-based phase.
        let vA = (boundary - originA.y + Double(a.y)) / Double(scale.y)
        let vB = Double(b.y) / Double(scale.y)
        XCTAssertEqual(wrapped(vA, period: size.y), wrapped(vB, period: size.y), accuracy: 0.00001)
    }

    func testFadeSideProjectionPreservesTwoRepeatPeriodWithUnequalScales() {
        let scale = SIMD2<Float>(0.003, 0.005)
        let screenPixelFactor = 0.001
        let size = SIMD2<Double>(13, 29)
        let origins = [-0.9, -0.7, 1.25]
        let boundary = 1.25
        let repeatWidth = size.x * Double(scale.x) / screenPixelFactor
        let expected = wrapped(boundary / screenPixelFactor, period: 2 * repeatWidth)
        for y in origins {
            let reduced = PolygonPatternGroup2d.patternOrigin(origin: SIMD2(1, y), pixelSize: size, scalingFactor: scale)
            let u = (boundary - y + Double(reduced.z)) / screenPixelFactor
            XCTAssertEqual(wrapped(u, period: 2 * repeatWidth), expected, accuracy: 0.00001)
        }
    }

    private func wrapped(_ value: Double, period: Double) -> Double {
        value - floor(value / period) * period
    }
}
