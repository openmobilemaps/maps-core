/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

import Foundation
import MapCoreSharedModule
import simd

/// Copies Objective-C coordinates once to avoid repeated getters and temporary objects in the vertex loop.
struct Quad2dGeometry {
    let topLeft: SIMD3<Double>
    let topRight: SIMD3<Double>
    let bottomLeft: SIMD3<Double>
    let bottomRight: SIMD3<Double>
    let texture: SIMD4<Double>
    let origin: SIMD3<Double>
    let is3d: Bool
    let webMercator: Bool
    let subdivision: Int32

    init(frame: MCQuad3dD, texture: MCRectD, origin: MCVec3D, is3d: Bool, webMercator: Bool, subdivision: Int32) {
        func value(_ point: MCVec3D) -> SIMD3<Double> { SIMD3(point.x, point.y, point.z) }
        topLeft = value(frame.topLeft)
        topRight = value(frame.topRight)
        bottomLeft = value(frame.bottomLeft)
        bottomRight = value(frame.bottomRight)
        self.texture = SIMD4(texture.x, texture.y, texture.width, texture.height)
        self.origin = value(origin)
        self.is3d = is3d
        self.webMercator = webMercator
        self.subdivision = subdivision
    }

    func vertices() -> [Vertex3DTexture] {
        func vertex(_ point: SIMD3<Double>, _ u: Float, _ v: Float) -> Vertex3DTexture {
            if is3d {
                let sinY = sin(point.y)
                return Vertex3DTexture(
                    x: Float(sinY * cos(point.x) - origin.x), y: Float(cos(point.y) - origin.y),
                    z: Float(-sinY * sin(point.x) - origin.z), textureU: u, textureV: v)
            }
            return Vertex3DTexture(
                x: Float(point.x - origin.x), y: Float(point.y - origin.y), z: 0, textureU: u, textureV: v)
        }
        if subdivision == 0 {
            return [
                vertex(bottomLeft, Float(texture.x), Float(texture.y) + Float(texture.w)),
                vertex(topLeft, Float(texture.x), Float(texture.y)),
                vertex(topRight, Float(texture.x) + Float(texture.z), Float(texture.y)),
                vertex(bottomRight, Float(texture.x) + Float(texture.z), Float(texture.y) + Float(texture.w)),
            ]
        }
        let n = 1 << Int(subdivision)
        let deltaTop = topRight - topLeft
        let deltaLeft = bottomLeft - topLeft
        let deltaRight = bottomRight - topRight
        var vertices: [Vertex3DTexture] = []
        vertices.reserveCapacity((n + 1) * (n + 1))
        func mercator(_ theta: Double) -> Double { log(tan((theta + .pi) * 0.5)) }
        func theta(_ top: Double, _ delta: Double, _ t: Double) -> Double { 2 * atan(exp(top + t * delta)) - .pi }

        // Axis-aligned tile quads have the same Mercator projection in every column.
        let sharedRows: [Double]
        if webMercator && topLeft.y == topRight.y && bottomLeft.y == bottomRight.y {
            let top = mercator(topLeft.y)
            let delta = mercator(bottomLeft.y) - top
            sharedRows = (0...n).map { theta(top, delta, Double($0) / Double(n)) }
        } else {
            sharedRows = []
        }
        for column in 0...n {
            let uFraction = Double(column) / Double(n)
            let start = topLeft + uFraction * deltaTop
            let down = (1 - uFraction) * deltaLeft + uFraction * deltaRight
            let u = Float(texture.x + uFraction * texture.z)
            // These values are constant along a column, including for nonrectangular quads.
            let top = webMercator && sharedRows.isEmpty ? mercator(start.y) : 0
            let delta =
                webMercator && sharedRows.isEmpty
                ? mercator(bottomLeft.y + uFraction * (bottomRight.y - bottomLeft.y)) - top : 0
            for row in 0...n {
                let vFraction = Double(row) / Double(n)
                var point = start + vFraction * down
                if webMercator {
                    point.y = sharedRows.isEmpty ? theta(top, delta, vFraction) : sharedRows[row]
                }
                vertices.append(vertex(point, u, Float(texture.y + vFraction * texture.w)))
            }
        }
        return vertices
    }

    static func indices(subdivision: Int32) -> [UInt16] {
        switch subdivision {
            case 0: return Topology.zero
            case 1: return Topology.one
            case 2: return Topology.two
            case 3: return Topology.three
            case 4: return Topology.four
            case 5: return Topology.five
            case 6: return Topology.six
            case 7: return Topology.seven
            default: return makeIndices(subdivision)
        }
    }

    private static func makeIndices(_ subdivision: Int32) -> [UInt16] {
        if subdivision == 0 { return [0, 2, 1, 0, 3, 2] }
        let n = 1 << Int(subdivision)
        var indices: [UInt16] = []
        indices.reserveCapacity(n * n * 6)
        for column in 0..<n {
            for row in 0..<n {
                let base = UInt16(row + column * (n + 1))
                let next = base + UInt16(n + 1)
                indices.append(base)
                indices.append(base + 1)
                indices.append(next + 1)
                indices.append(base)
                indices.append(next + 1)
                indices.append(next)
            }
        }
        return indices
    }

    // Lazy, immutable topology arrays are shared by every quad of the same resolution.
    private enum Topology {
        static let zero = makeIndices(0)
        static let one = makeIndices(1)
        static let two = makeIndices(2)
        static let three = makeIndices(3)
        static let four = makeIndices(4)
        static let five = makeIndices(5)
        static let six = makeIndices(6)
        static let seven = makeIndices(7)
    }
}
