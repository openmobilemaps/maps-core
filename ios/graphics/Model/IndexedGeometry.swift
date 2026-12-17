/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

import Foundation
import MapCoreSharedModule
@preconcurrency import Metal

/// Immutable geometry shared by draws with independent shaders, textures and stencil state.
final class IndexedGeometry: MCIndexedGeometryInterface, @unchecked Sendable {
    enum Kind { case line2d, line3d, polygon, polygonPattern }

    let vertices: MTLBuffer
    let indices: MTLBuffer
    enum VertexLayout { case standard, compactLine }
    let vertexLayout: VertexLayout
    let indexType: MTLIndexType
    let indexCount: Int
    let origin: MCVec3D
    let kind: Kind

    init?(device: MTLDevice, vertices: MCSharedBytes, indices: MCSharedBytes, origin: MCVec3D, kind: Kind, vertexLayout: VertexLayout = .standard) {
        guard let vertexBuffer = device.makeBuffer(from: vertices),
            let indexBuffer = device.makeBuffer(from: indices)
        else { return nil }
        self.vertices = vertexBuffer
        self.indices = indexBuffer
        self.vertexLayout = vertexLayout
        self.indexType = indices.bytesPerElement == 2 ? .uint16 : .uint32
        self.indexCount = Int(indices.elementCount)
        self.origin = origin
        self.kind = kind
    }
}
