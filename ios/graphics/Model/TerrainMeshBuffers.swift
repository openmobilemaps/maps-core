import Foundation
import MapCoreSharedModule
@preconcurrency import Metal

/// Owns Metal uploads of fixed terrain geometry and culls off-screen control patches.
final class TerrainMeshBuffers {
    private static let logCulling = ProcessInfo.processInfo.environment["OMM_TERRAIN_CULLING_STATS"] == "1"
    private(set) var settings: Int32? {
        didSet {
            guard oldValue != settings else { return }
            dirty = true
            if settings == nil { clear() }
        }
    }
    var vertices = Data() { didSet { dirty = true } }
    var indices = Data() { didSet { dirty = true } }
    var origin = MCVec3D(x: 0, y: 0, z: 0)
    var webMercator = false { didSet { if oldValue != webMercator { dirty = true } } }
    private var dirty = true
    private var mesh: MCTerrainMeshInterface?
    private(set) var vertexBuffer: MTLBuffer?
    private(set) var factorBuffer: MTLBuffer?
    private var visibleBuffer: MTLBuffer?
    private var visibleData = Data()
    private var factorData = Data()
    private var factorsAreUniform = false
    private var visibleFactorBuffer: MTLBuffer?
    private var visibleFactorIndices = Data()
    private let makeBuffer: (MTLDevice, Data) -> MTLBuffer?
    struct SoftwareBuffer {
        let vertices: MTLBuffer
        let indices: MTLBuffer
        let firstPatch: Int
        let patchCount: Int
        let indicesPerPatch: Int
        let indexElementSize: Int
    }
    private(set) var softwareBuffers: [SoftwareBuffer] = []
    private var hardwareMode = true
    var displacementEnabled = false
    var heightOffset: Float = 0

    init(
        makeBuffer: @escaping (MTLDevice, Data) -> MTLBuffer? = { device, data in
            data.withUnsafeBytes { device.makeBuffer(bytes: $0.baseAddress!, length: data.count) }
        }
    ) {
        self.makeBuffer = makeBuffer
    }

    func setSubdivisionFactor(_ factor: Int32) {
        settings = factor > 5 ? 1 << min(factor, 9) : nil
    }

    func clear() {
        mesh = nil
        vertexBuffer = nil
        factorBuffer = nil
        visibleBuffer = nil
        visibleData = Data()
        factorData = Data()
        factorsAreUniform = false
        visibleFactorBuffer = nil
        visibleFactorIndices = Data()
        softwareBuffers.removeAll()
        dirty = true
    }

    // Encoders retain their buffers through completion. Never overwrite a submitted buffer.
    func visibilityBuffer(for data: Data, device: MTLDevice) -> MTLBuffer? {
        if visibleData != data || visibleBuffer == nil {
            guard !data.isEmpty, let buffer = makeBuffer(device, data) else { return nil }
            visibleBuffer = buffer
            visibleData = data
        }
        return visibleBuffer
    }

    // Metal indexes factors by drawPatchIndex, independently of patchIndexBuffer.
    // Keep the fixed factors in the same order as the selected control patches.
    func visibleFactorsBuffer(for visible: Data, device: MTLDevice) -> MTLBuffer? {
        guard let factorBuffer, !visible.isEmpty, visible.count % 4 == 0 else { return nil }
        if factorsAreUniform { return factorBuffer }
        if visibleFactorIndices == visible, let visibleFactorBuffer { return visibleFactorBuffer }
        let stride = indices.isEmpty ? 12 : 8
        var packed = Data(count: visible.count / 4 * stride)
        var valid = true
        packed.withUnsafeMutableBytes { destination in
            factorData.withUnsafeBytes { source in
                visible.withUnsafeBytes { patches in
                    for drawIndex in 0..<(visible.count / 4) {
                        let patch = Int(patches.loadUnaligned(fromByteOffset: drawIndex * 4, as: UInt32.self))
                        guard patch < factorData.count / stride else {
                            valid = false
                            return
                        }
                        destination.baseAddress!.advanced(by: drawIndex * stride)
                            .copyMemory(from: source.baseAddress!.advanced(by: patch * stride), byteCount: stride)
                    }
                }
            }
        }
        guard valid, let buffer = makeBuffer(device, packed) else { return nil }
        // A fresh buffer preserves factors retained by an earlier encoded draw.
        visibleFactorBuffer = buffer
        visibleFactorIndices = visible
        return buffer
    }

    func setSoftwareGeometry(_ data: Data, indices: Data, origin: MCVec3D, quad: Bool = false) {
        self.origin = origin
        var converted: [Vertex3DTextureTessellated] = []
        data.withUnsafeBytes { raw in
            let count = data.count / 32
            let order = quad ? [1, 2, 0, 3] : Array(0..<count)
            for i in order {
                func value(_ slot: Int) -> Float { raw.loadUnaligned(fromByteOffset: i * 32 + slot * 4, as: Float.self) }
                let x = Double(value(0)) + origin.x
                let y = Double(value(1)) + origin.y
                let z = Double(value(2)) + origin.z
                let radius = sqrt(x * x + y * y + z * z)
                converted.append(
                    Vertex3DTextureTessellated(
                        x: value(0), y: value(1), z: value(2),
                        frameX: Float(atan2(z, -x)), frameY: Float(-acos(max(-1, min(1, y / max(radius, .leastNonzeroMagnitude))))),
                        textureU: value(4), textureV: value(5), skirtOffset: quad ? 0 : value(6)))
            }
        }
        vertices = converted.withUnsafeBytes { Data($0) }
        self.indices = quad ? Data() : indices
    }

    func prepare(device: MTLDevice, hardware: Bool = true) -> Bool {
        guard let settings, !vertices.isEmpty else { return false }
        if hardwareMode != hardware {
            clear()
            hardwareMode = hardware
        }
        if dirty {
            mesh = MCTerrainMeshInterface.create(vertices, indices: indices, origin: origin, webMercator: webMercator, subdivisions: settings, patchSubdivisions: hardware && !(device.supportsFamily(.apple5) || device.supportsFamily(.mac2)) ? 16 : 32)
            if let data = mesh?.getVertices(), !data.isEmpty {
                vertexBuffer = makeBuffer(device, data)
            } else {
                vertexBuffer = nil
            }
            let raw = mesh?.getFactors() ?? Data()
            let triangle = !indices.isEmpty
            var factors: [UInt16] = []
            raw.withUnsafeBytes { bytes in
                for start in stride(from: 0, to: raw.count / 4, by: 6) {
                    let slots = triangle ? [0, 1, 2, 4] : [0, 1, 2, 3, 4, 5]
                    for slot in slots { factors.append(Half(bytes.loadUnaligned(fromByteOffset: (start + slot) * 4, as: Float.self)).bits) }
                }
            }
            factorData = factors.withUnsafeBytes { Data($0) }
            factorBuffer = factors.isEmpty ? nil : makeBuffer(device, factorData)
            let components = triangle ? 4 : 6
            factorsAreUniform =
                !factors.isEmpty
                && stride(from: 0, to: factors.count, by: components)
                    .allSatisfy {
                        factors[$0..<($0 + components)].elementsEqual(factors.prefix(components))
                    }
            visibleFactorBuffer = nil
            visibleFactorIndices = Data()
            guard vertexBuffer != nil, factorBuffer != nil else {
                clear()
                return false
            }
            if !hardware {
                var buffers: [SoftwareBuffer] = []
                for batch in mesh?.getSoftwareBatches() ?? [] {
                    guard !batch.vertices.isEmpty, !batch.indices.isEmpty,
                        let vertices = makeBuffer(device, batch.vertices),
                        let indices = makeBuffer(device, batch.indices)
                    else {
                        clear()
                        return false
                    }
                    buffers.append(
                        SoftwareBuffer(
                            vertices: vertices, indices: indices,
                            firstPatch: Int(batch.firstPatch), patchCount: Int(batch.patchCount),
                            indicesPerPatch: batch.indices.count / Int(batch.indexElementSize) / Int(batch.patchCount),
                            indexElementSize: Int(batch.indexElementSize)))
                }
                softwareBuffers = buffers
            }
            dirty = false
        }
        return vertexBuffer != nil && factorBuffer != nil
    }

    func draw(encoder: MTLRenderCommandEncoder, device: MTLDevice, vp: Int64, model: Int64, origin: MCVec3D, context: RenderingContext) {
        guard let mesh, let vertexBuffer, let factorBuffer else { return }
        let matrix: (Int64) -> Data = { address in
            guard let pointer = UnsafeRawPointer(bitPattern: Int(address)) else { return Data() }
            return Data(bytes: pointer, count: 64)
        }
        let vpData = matrix(vp)
        let modelData = matrix(model)
        mesh.setDisplacementBound(context.terrainPatchCullingEnabled ? context.terrainDisplacementBound(enabled: displacementEnabled, heightOffset: heightOffset) : -1)
        let visible = mesh.visiblePatches(vpData, model: modelData, renderOrigin: origin)
        if Self.logCulling {
            let total = factorBuffer.length / (indices.isEmpty ? 12 : 8)
            fputs("terrain-culling frame=\(context.frameNumber) total=\(total) visible=\(visible.count / 4)\n", stderr)
        }
        guard !visible.isEmpty else { return }
        if !hardwareMode {
            visible.withUnsafeBytes { raw in
                var next = 0
                func patch(at offset: Int) -> Int { Int(raw.loadUnaligned(fromByteOffset: offset, as: UInt32.self)) }
                for batch in softwareBuffers {
                    encoder.setVertexBuffer(batch.vertices, offset: 0, index: 0)
                    let end = batch.firstPatch + batch.patchCount
                    while next < visible.count, patch(at: next) < end {
                        let first = patch(at: next)
                        var last = first
                        next += 4
                        while next < visible.count, patch(at: next) == last + 1, patch(at: next) < end {
                            last += 1
                            next += 4
                        }
                        encoder.drawIndexedPrimitives(
                            type: .triangle,
                            indexCount: (last - first + 1) * batch.indicesPerPatch,
                            indexType: batch.indexElementSize == MemoryLayout<UInt32>.stride ? .uint32 : .uint16,
                            indexBuffer: batch.indices, indexBufferOffset: (first - batch.firstPatch) * batch.indicesPerPatch * batch.indexElementSize)
                    }
                }
            }
            return
        }
        guard let visibleBuffer = visibilityBuffer(for: visible, device: device),
            let selectedFactors = visibleFactorsBuffer(for: visible, device: device)
        else { return }
        encoder.setVertexBuffer(vertexBuffer, offset: 0, index: 0)
        encoder.setTessellationFactorBuffer(selectedFactors, offset: 0, instanceStride: 0)
        encoder.drawPatches(
            numberOfPatchControlPoints: indices.isEmpty ? 4 : 3, patchStart: 0,
            patchCount: visible.count / 4, patchIndexBuffer: visibleBuffer,
            patchIndexBufferOffset: 0, instanceCount: 1, baseInstance: 0)
    }
}
