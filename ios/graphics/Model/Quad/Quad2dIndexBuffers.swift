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
@preconcurrency import Metal

/// Context-owned index buffers, populated once and shared read-only by quads.
struct Quad2dIndexBuffers: Sendable {
    private let device: MTLDevice
    private let buffers: [MTLBuffer?]

    init(device: MTLDevice) {
        self.device = device
        buffers = (0...6).map { Self.makeBuffer(device: device, subdivision: Int32($0)) }
    }

    func buffer(subdivision: Int32) -> MTLBuffer? {
        let index = Int(subdivision)
        if buffers.indices.contains(index), let buffer = buffers[index] {
            return buffer
        }
        // Higher levels and failed initial allocations get a private buffer. Never
        // resize or overwrite a shared buffer when a quad changes subdivision.
        return Self.makeBuffer(device: device, subdivision: subdivision)
    }

    private static func makeBuffer(device: MTLDevice, subdivision: Int32) -> MTLBuffer? {
        let indices = Quad2dGeometry.indices(subdivision: subdivision)
        let buffer = indices.withUnsafeBytes { bytes -> MTLBuffer? in
            guard let address = bytes.baseAddress else { return nil }
            return device.makeBuffer(bytes: address, length: bytes.count, options: .storageModeShared)
        }
        buffer?.label = "Quad2d indices subdivision \(subdivision)"
        return buffer
    }
}
