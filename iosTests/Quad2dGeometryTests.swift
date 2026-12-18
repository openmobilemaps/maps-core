import Foundation
import MapCoreSharedModule
import XCTest

@testable import MapCore

final class Quad2dGeometryTests: XCTestCase {
    func testGeometryMatchesOriginalBuilder() {
        for factor: Int32 in [0, 1, 4, 7] {
            for spherical in [false, true] {
                for mercator in [false, true] {
                    for warped in [false, true] {
                        let frame = makeFrame(warped: warped)
                        let texture = MCRectD(x: 0.13, y: 0.21, width: 0.63, height: 0.57)
                        let origin = MCVec3D(x: 0.4, y: -0.3, z: 0.2)
                        let input = Quad2dGeometry(frame: frame, texture: texture, origin: origin, is3d: spherical, webMercator: mercator, subdivision: factor)
                        let actual = input.vertices()
                        let expected = originalGeometry(frame: frame, textureCoordinates: texture, origin: origin, is3d: spherical, webMercator: mercator, sFactor: factor)
                        XCTAssertEqual(actual.count, expected.vertices.count)
                        XCTAssertEqual(Quad2dGeometry.indices(subdivision: factor), expected.indices)
                        for (a, b) in zip(actual, expected.vertices) {
                            for component in 0..<3 {
                                XCTAssertEqual(a.position[component], b.position[component], accuracy: 0.0000001)
                            }
                            XCTAssertEqual(a.textureCoordinate, b.textureCoordinate)
                        }
                    }
                }
            }
        }
    }

    func testGeometryBenchmark() throws {
        guard ProcessInfo.processInfo.environment["OMM_QUAD_BENCHMARK"] == "1" else {
            throw XCTSkip("Set OMM_QUAD_BENCHMARK=1 for the paired CPU benchmark")
        }
        let frame = makeFrame()
        let texture = MCRectD(x: 0, y: 0, width: 1, height: 1)
        let origin = MCVec3D(x: 0, y: 0, z: 0)
        for factor: Int32 in [0, 4, 7] {
            _ = Quad2dGeometry.indices(subdivision: factor)
            let count = factor == 7 ? 300 : 10000
            var checksum: Float = 0
            func time(_ body: () -> Float) -> Double {
                let start = DispatchTime.now().uptimeNanoseconds
                for _ in 0..<count { checksum += body() }
                return Double(DispatchTime.now().uptimeNanoseconds - start) / Double(count) / 1000
            }
            let before = time {
                let geometry = originalGeometry(frame: frame, textureCoordinates: texture, origin: origin, is3d: false, webMercator: true, sFactor: factor)
                return geometry.vertices.last!.position.x + Float(geometry.indices.last!)
            }
            let after = time {
                let next = Quad2dGeometry(frame: frame, texture: texture, origin: origin, is3d: false, webMercator: true, subdivision: factor)
                let vertices = next.vertices()
                let indices = Quad2dGeometry.indices(subdivision: factor)
                return vertices.last!.position.x + Float(indices.last!)
            }
            print("Quad CPU subdivision \(factor): original \(before) us, optimized \(after) us, checksum \(checksum)")
            XCTAssertTrue(checksum.isFinite)
        }
    }

    private func makeFrame(x: Double = 0.1, warped: Bool = false) -> MCQuad3dD {
        MCQuad3dD(topLeft: MCVec3D(x: x, y: -0.7, z: 3), topRight: MCVec3D(x: x + 0.01, y: warped ? -0.71 : -0.7, z: 4), bottomRight: MCVec3D(x: x + 0.012, y: warped ? -0.725 : -0.72, z: 6), bottomLeft: MCVec3D(x: x - 0.001, y: -0.72, z: 5))
    }

    // Frozen pre-optimization builder: compare vertex positions, UVs and winding, not implementation details.
    @inline(never)
    private func originalGeometry(frame: MCQuad3dD, textureCoordinates: MCRectD, origin: MCVec3D, is3d: Bool, webMercator: Bool, sFactor: Int32) -> (vertices: [Vertex3DTexture], indices: [UInt16]) {
        var vertices: [Vertex3DTexture] = []
        var indices: [UInt16] = []

        func transform(_ coordinate: MCVec3D) -> MCVec3D {
            if is3d {
                let x = 1.0 * sin(coordinate.y) * cos(coordinate.x) - origin.x
                let y = 1.0 * cos(coordinate.y) - origin.y
                let z = -1.0 * sin(coordinate.y) * sin(coordinate.x) - origin.z
                return MCVec3D(x: x, y: y, z: z)
            } else {
                let x = coordinate.x - origin.x
                let y = coordinate.y - origin.y
                return MCVec3D(x: x, y: y, z: 0)
            }
        }

        if sFactor == 0 {
            /*
             The quad is made out of 4 vertices as following
             B----C
             |    |
             |    |
             A----D
             Where A-C are joined to form two triangles
             */
            vertices = [
                Vertex3DTexture(
                    position: transform(frame.bottomLeft),
                    textureU: textureCoordinates.xF,
                    textureV: textureCoordinates.yF + textureCoordinates.heightF
                ),  // A
                Vertex3DTexture(
                    position: transform(frame.topLeft),
                    textureU: textureCoordinates.xF,
                    textureV: textureCoordinates.yF),  // B
                Vertex3DTexture(
                    position: transform(frame.topRight),
                    textureU: textureCoordinates.xF + textureCoordinates.widthF,
                    textureV: textureCoordinates.yF),  // C
                Vertex3DTexture(
                    position: transform(frame.bottomRight),
                    textureU: textureCoordinates.xF + textureCoordinates.widthF,
                    textureV: textureCoordinates.yF + textureCoordinates.heightF
                ),  // D
            ]
            indices = [
                0, 2, 1,  // ACB
                0, 3, 2,  // ADC
            ]

        } else {

            let numSubd = Int(pow(2.0, Double(sFactor)))

            let deltaRTop = MCVec3D(
                x: Double(frame.topRight.x - frame.topLeft.x),
                y: Double(frame.topRight.y - frame.topLeft.y),
                z: Double(frame.topRight.z - frame.topLeft.z))
            let deltaDLeft = MCVec3D(
                x: Double(frame.bottomLeft.x - frame.topLeft.x),
                y: Double(frame.bottomLeft.y - frame.topLeft.y),
                z: Double(frame.bottomLeft.z - frame.topLeft.z))
            let deltaDRight = MCVec3D(
                x: Double(frame.bottomRight.x - frame.topRight.x),
                y: Double(frame.bottomRight.y - frame.topRight.y),
                z: Double(frame.bottomRight.z - frame.topRight.z))

            for iR in 0...numSubd {
                let pcR = Double(iR) / Double(numSubd)
                let originX = frame.topLeft.x + pcR * deltaRTop.x
                let originY = frame.topLeft.y + pcR * deltaRTop.y
                let originZ = frame.topLeft.z + pcR * deltaRTop.z
                for iD in 0...numSubd {
                    let pcD = Double(iD) / Double(numSubd)
                    let deltaDX =
                        pcD * ((1.0 - pcR) * deltaDLeft.x + pcR * deltaDRight.x)
                    let deltaDY =
                        pcD * ((1.0 - pcR) * deltaDLeft.y + pcR * deltaDRight.y)
                    let deltaDZ =
                        pcD * ((1.0 - pcR) * deltaDLeft.z + pcR * deltaDRight.z)

                    let u: Float = Float(
                        textureCoordinates.x + pcR * textureCoordinates.width)
                    let v: Float = Float(
                        textureCoordinates.y + pcD * textureCoordinates.height)

                    var projectedY = originY + deltaDY
                    if webMercator {
                        let topTheta = frame.topLeft.y + pcR * (frame.topRight.y - frame.topLeft.y)
                        let bottomTheta = frame.bottomLeft.y + pcR * (frame.bottomRight.y - frame.bottomLeft.y)
                        let topMercatorY = log(tan((topTheta + .pi) * 0.5))
                        let bottomMercatorY = log(tan((bottomTheta + .pi) * 0.5))
                        projectedY = 2.0 * atan(exp(topMercatorY + pcD * (bottomMercatorY - topMercatorY))) - .pi
                    }

                    vertices.append(
                        Vertex3DTexture(
                            position: transform(
                                .init(
                                    x: originX + deltaDX, y: projectedY,
                                    z: originZ + deltaDZ)), textureU: u,
                            textureV: v))

                    if iR < numSubd && iD < numSubd {
                        let baseInd = UInt16(iD + (iR * (numSubd + 1)))
                        let baseIndNextCol = UInt16(
                            baseInd + UInt16(numSubd + 1))
                        indices.append(contentsOf: [
                            baseInd, baseInd + 1, baseIndNextCol + 1, baseInd,
                            baseIndNextCol + 1, baseIndNextCol,
                        ])
                    }
                }
            }
        }

        return (vertices, indices)
    }
}
