import Foundation
import MapCoreSharedModule
import Metal
import XCTest

@testable import MapCore

final class InstancedBufferLifetimeTests: XCTestCase {
    func testTextInstanceUpdatesPreserveEncodedFrame() throws {
        guard MTLCreateSystemDefaultDevice() != nil else { throw XCTSkip("Metal device required") }
        let object = TextInstanced(shader: TextInstancedShader(unitSphere: true), metalContext: MetalContext.current)
        try assertQueuedFrameIsUnchanged(
            object: object,
            fields: [
                .init(name: "positionsBuffer", set: object.setPositions),
                .init(name: "alphasBuffer", set: object.setAlphas),
                .init(name: "referencePositionsBuffer", set: object.setReferencePositions),
                .init(name: "textureCoordinatesBuffer", set: object.setTextureCoordinates),
                .init(name: "scalesBuffer", set: object.setScales),
                .init(name: "rotationsBuffer", set: object.setRotations),
                .init(name: "styleIndicesBuffer", set: object.setStyleIndices),
                .init(name: "styleBuffer", set: object.setStyles),
            ])
    }

    func testIconInstanceUpdatesPreserveEncodedFrame() throws {
        guard MTLCreateSystemDefaultDevice() != nil else { throw XCTSkip("Metal device required") }
        let object = Quad2dInstanced(shader: AlphaInstancedShader(), metalContext: MetalContext.current)
        try assertQueuedFrameIsUnchanged(
            object: object,
            fields: [
                .init(name: "positionsBuffer", set: object.setPositions),
                .init(name: "scalesBuffer", set: object.setScales),
                .init(name: "rotationsBuffer", set: object.setRotations),
                .init(name: "textureCoordinatesBuffer", set: object.setTextureCoordinates),
                .init(name: "alphaBuffer", set: object.setAlphas),
                .init(name: "offsetsBuffer", set: object.setPositionOffset),
            ])
    }

    func testStretchedIconUpdatesPreserveEncodedFrame() throws {
        guard MTLCreateSystemDefaultDevice() != nil else { throw XCTSkip("Metal device required") }
        let object = Quad2dStretchedInstanced(shader: AlphaInstancedShader(), metalContext: MetalContext.current)
        try assertQueuedFrameIsUnchanged(
            object: object,
            fields: [
                .init(name: "positionsBuffer", set: object.setPositions),
                .init(name: "scalesBuffer", set: object.setScales),
                .init(name: "rotationsBuffer", set: object.setRotations),
                .init(name: "textureCoordinatesBuffer", set: object.setTextureCoordinates),
                .init(name: "alphaBuffer", set: object.setAlphas),
                .init(name: "stretchInfoBuffer", set: object.setStretchInfos),
            ])
    }

    func testTextWithMissingAlphaSkipsDraw() throws {
        try assertMissingTextInputSkipsDraw(unitSphere: false) { object in
            object.setAlphas(MCSharedBytes(address: 0, elementCount: 0, bytesPerElement: 1))
        }
    }

    func testSphereTextWithMissingReferencePositionSkipsDraw() throws {
        try assertMissingTextInputSkipsDraw(unitSphere: true) { object in
            object.setReferencePositions(MCSharedBytes(address: 0, elementCount: 0, bytesPerElement: 1))
        }
    }

    private func assertMissingTextInputSkipsDraw(unitSphere: Bool, clear: (TextInstanced) -> Void) throws {
        guard let device = MTLCreateSystemDefaultDevice() else { throw XCTSkip("Metal device required") }
        let object = TextInstanced(shader: TextInstancedShader(unitSphere: unitSphere), metalContext: .current)
        object.setFrame(
            MCQuad2dD(
                topLeft: MCVec2D(x: -1, y: 1), topRight: MCVec2D(x: 1, y: 1),
                bottomRight: MCVec2D(x: 1, y: -1), bottomLeft: MCVec2D(x: -1, y: -1)),
            origin: MCVec3D(x: 0, y: 0, z: 0), is3d: unitSphere)
        object.setInstanceCount(2)
        for setter in [
            object.setPositions, object.setAlphas, object.setReferencePositions,
            object.setTextureCoordinates, object.setScales, object.setRotations,
            object.setStyleIndices, object.setStyles,
        ] {
            set(Field(name: "input", set: setter), bytes: [UInt8](repeating: 0, count: 64))
        }
        // Clearing simulates the nil field produced when growth cannot allocate.
        clear(object)
        let descriptor = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: 2, height: 2, mipmapped: false)
        descriptor.usage = .renderTarget
        let pass = MTLRenderPassDescriptor()
        pass.colorAttachments[0].texture = try XCTUnwrap(device.makeTexture(descriptor: descriptor))
        pass.colorAttachments[0].loadAction = .clear
        pass.colorAttachments[0].storeAction = .store
        let command = try XCTUnwrap(device.makeCommandQueue()?.makeCommandBuffer())
        let encoder = try XCTUnwrap(command.makeRenderCommandEncoder(descriptor: pass))
        object.render(
            encoder: encoder, context: RenderingContext(),
            renderPass: MCRenderPassConfig(
                renderPass: 0, isPassMasked: false, renderTarget: nil,
                stencilReadMask: 0, stencilReadReference: 0, stencilWriteMask: 0, stencilWriteReference: 0),
            vpMatrix: 0, mMatrix: 0, origin: MCVec3D(x: 0, y: 0, z: 0), isMasked: false,
            screenPixelAsRealMeterFactor: 1, isScreenSpaceCoords: false)
        encoder.endEncoding()
        command.commit()
        command.waitUntilCompleted()
        XCTAssertEqual(command.status, .completed, command.error?.localizedDescription ?? "Missing inputs must suppress drawing")
    }

    private struct Field {
        let name: String
        let set: (MCSharedBytes) -> Void
    }

    private func assertQueuedFrameIsUnchanged(object: AnyObject, fields: [Field]) throws {
        let device = MetalContext.current.device
        let command = try XCTUnwrap(MetalContext.current.commandQueue.makeCommandBuffer())
        let blit = try XCTUnwrap(command.makeBlitCommandEncoder())
        var snapshots: [(name: String, old: MTLBuffer, readback: MTLBuffer, original: [UInt8], updated: [UInt8])] = []

        for (index, field) in fields.enumerated() {
            let original = [UInt8](repeating: UInt8(index + 1), count: 32)
            let updated = [UInt8](repeating: UInt8(index + 101), count: 32)
            set(field, bytes: original)
            let old = try XCTUnwrap(buffer(named: field.name, in: object))
            let readback = try XCTUnwrap(device.makeBuffer(length: original.count, options: .storageModeShared))
            blit.copy(from: old, sourceOffset: 0, to: readback, destinationOffset: 0, size: original.count)
            snapshots.append((field.name, old, readback, original, updated))
        }
        blit.endEncoding()

        // The first frame has been encoded, but its command buffer has not run yet.
        for (field, snapshot) in zip(fields, snapshots) {
            set(field, bytes: snapshot.updated)
        }
        command.commit()
        command.waitUntilCompleted()
        XCTAssertEqual(command.status, .completed)

        for snapshot in snapshots {
            let current = try XCTUnwrap(buffer(named: snapshot.name, in: object))
            XCTAssertFalse(snapshot.old === current, "\(snapshot.name) must publish a fresh buffer")
            XCTAssertEqual(bytes(in: current, count: snapshot.updated.count), snapshot.updated, snapshot.name)
            XCTAssertEqual(bytes(in: snapshot.old, count: snapshot.original.count), snapshot.original, snapshot.name)
            XCTAssertEqual(bytes(in: snapshot.readback, count: snapshot.original.count), snapshot.original, "Queued GPU read of \(snapshot.name)")
        }
        for field in fields {
            field.set(MCSharedBytes(address: 0, elementCount: 0, bytesPerElement: 1))
            XCTAssertNil(buffer(named: field.name, in: object), "An empty upload must clear \(field.name)")
        }
    }

    private func set(_ field: Field, bytes: [UInt8]) {
        bytes.withUnsafeBytes { rawBytes in
            field.set(
                MCSharedBytes(
                    address: Int64(Int(bitPattern: rawBytes.baseAddress)),
                    elementCount: Int32(bytes.count), bytesPerElement: 1))
        }
    }

    private func buffer(named name: String, in object: AnyObject) -> MTLBuffer? {
        guard let value = Mirror(reflecting: object).children.first(where: { $0.label == name })?.value else {
            return nil
        }
        return value as? MTLBuffer
    }

    private func bytes(in buffer: MTLBuffer, count: Int) -> [UInt8] {
        Array(UnsafeBufferPointer(start: buffer.contents().assumingMemoryBound(to: UInt8.self), count: count))
    }
}
