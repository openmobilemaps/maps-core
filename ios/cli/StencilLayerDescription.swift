import Foundation
import MapCore
import MapCoreSharedModule

/// Data-driven native stencil scenes shared with the JVM rendering corpus.
struct StencilLayerDescription: Decodable {
    let bounds: [Double]
    let maskBounds: [Double]
    let color: [Float]
    let drawCount: Int
    let cases: [Case]

    struct Case: Decodable {
        enum Primitive: String, Decodable { case polygon, quad }
        let primitive: Primitive
        let inverse: Bool
        let passMasked: Bool
        let offset: [Double]
    }

    private struct Failure: Error, CustomStringConvertible {
        let description: String
    }

    func add(to map: MCMapInterface) throws {
        for rect in [bounds, maskBounds] {
            guard rect.count == 4, rect.allSatisfy(\.isFinite), rect[0] < rect[2], rect[1] < rect[3] else {
                throw Failure(description: "stencil bounds require [west, south, east, north] with positive area")
            }
        }
        guard color.count == 4, color.allSatisfy({ $0.isFinite && (0...1).contains($0) }), drawCount > 0, !cases.isEmpty,
            cases.allSatisfy({ $0.offset.count == 2 && $0.offset.allSatisfy(\.isFinite) })
        else { throw Failure(description: "stencil requires RGBA color in [0,1], positive drawCount and cases with [longitude, latitude] offsets") }
        for testCase in cases { map.addLayer(StencilLayer(scene: self, testCase: testCase)) }
    }
}

private final class StencilLayer: NSObject, MCLayerInterface {
    private let scene: StencilLayerDescription
    private let testCase: StencilLayerDescription.Case
    private let polygons = MCPolygonLayerInterface.create()!
    private var delegate: MCLayerInterface { polygons.asLayerInterface()! }
    private var quad: MCGraphicsObjectInterface?
    private var context: MCRenderingContextInterface?

    init(scene: StencilLayerDescription, testCase: StencilLayerDescription.Case) {
        self.scene = scene
        self.testCase = testCase
        super.init()
        polygons.setLayerClickable(false)
    }

    private func rectangle(_ bounds: [Double]) -> MCPolygonCoord {
        let (left, bottom, right, top) = (bounds[0], bounds[1], bounds[2], bounds[3])
        return MCPolygonCoord(
            positions: [[left, top], [right, top], [right, bottom], [left, bottom], [left, top]]
                .map {
                    MCCoord(systemIdentifier: 4326, x: $0[0] + testCase.offset[0], y: $0[1] + testCase.offset[1], z: 0)
                }, holes: [])
    }

    func onAdded(_ mapInterface: MCMapInterface?, layerIndex: Int32) {
        guard let map = mapInterface else { return }
        delegate.onAdded(map, layerIndex: layerIndex)
        context = map.getRenderingContext()
        let geometry = rectangle(scene.bounds)
        let color = MCColor(r: scene.color[0], g: scene.color[1], b: scene.color[2], a: scene.color[3])
        polygons.add(MCPolygonInfo(identifier: "stencil-content", coordinates: geometry, color: color, highlight: color))
        let mask = MCPolygonMaskObjectInterface.create(map.getGraphicsObjectFactory(), conversionHelper: map.getCoordinateConverterHelper(), is3d: false)!
        mask.setPolygon(rectangle(scene.maskBounds), origin: MCVec3D(x: 0, y: 0, z: 0))
        delegate.setMaskingObject(mask.getPolygonObject()!.asMaskingObject())
        if testCase.primitive == .quad {
            let shader = map.getShaderFactory()!.createAlphaShader()!
            shader.updateAlpha(scene.color[3])
            let object = map.getGraphicsObjectFactory()!.createQuad(shader.asShaderProgram())!
            let points = geometry.positions.map { map.getCoordinateConverterHelper()!.convert(toRenderSystem: $0) }
                .map { MCVec3D(x: $0.x, y: $0.y, z: $0.z) }
            object.setFrame(
                MCQuad3dD(topLeft: points[0], topRight: points[1], bottomRight: points[2], bottomLeft: points[3]),
                textureCoordinates: MCRectD(x: 0, y: 0, width: 1, height: 1), origin: MCVec3D(x: 0, y: 0, z: 0), is3d: false)
            let texture = map.getGraphicsObjectFactory()!.createMutableTextureHolder(Data(scene.color.prefix(3).map { UInt8(($0 * 255).rounded()) } + [255]), width: 1, height: 1)!
            object.loadTexture(context, textureHolder: texture.asTextureHolder())
            quad = object.asGraphicsObject()
        }
    }

    func update() {
        delegate.update()
        if let quad, !quad.isReady() { quad.setup(context) }
    }
    func buildRenderPasses() -> [MCRenderPassInterface] {
        delegate.buildRenderPasses()
            .map { pass in
                let objects: [MCRenderObjectInterface] = quad.map { [StencilQuadRenderObject(object: $0)] } ?? pass.getRenderObjects()
                for object in objects { object.getGraphicsObject()?.setIsInverseMasked(testCase.inverse) }
                // Repeated translucent draws expose overlap suppression in the screenshot.
                return StencilRenderPass(objects: Array(repeating: objects, count: scene.drawCount).flatMap { $0 }, mask: pass.getMaskingObject(), passMasked: testCase.passMasked)
            }
    }
    func isReadyToRenderOffscreen() -> MCLayerReadyState {
        if let quad, !quad.isReady() { return .NOT_READY }
        return delegate.isReadyToRenderOffscreen()
    }
    func onRemoved() {
        delegate.onRemoved()
        quad?.clear()
    }
    func pause() {
        delegate.pause()
        quad?.pause()
    }
    func resume() {
        delegate.resume()
        quad?.resume(context)
    }
    func setMaskingObject(_ maskingObject: MCMaskingObjectInterface?) { delegate.setMaskingObject(maskingObject) }
    func buildComputePasses() -> [MCComputePassInterface] { delegate.buildComputePasses() }
    func hide() { delegate.hide() }
    func show() { delegate.show() }
    func setAlpha(_ alpha: Float) { delegate.setAlpha(alpha) }
    func getAlpha() -> Float { delegate.getAlpha() }
    func setScissorRect(_ rect: MCRectI?) { delegate.setScissorRect(rect) }
    func enableAnimations(_ enabled: Bool) { delegate.enableAnimations(enabled) }
    func setErrorManager(_ manager: MCErrorManager?) { delegate.setErrorManager(manager) }
    func forceReload() { delegate.forceReload() }
    func setPrimaryRenderTarget(_ target: MCRenderTargetInterface?) { delegate.setPrimaryRenderTarget(target) }
}

private final class StencilRenderPass: NSObject, MCRenderPassInterface {
    private var objects: [MCRenderObjectInterface]
    private let mask: MCMaskingObjectInterface?
    private let passMasked: Bool
    init(objects: [MCRenderObjectInterface], mask: MCMaskingObjectInterface?, passMasked: Bool) {
        self.objects = objects
        self.mask = mask
        self.passMasked = passMasked
    }
    func getRenderObjects() -> [MCRenderObjectInterface] { objects }
    func addRenderObject(_ object: MCRenderObjectInterface?) { if let object { objects.append(object) } }
    func getRenderPassConfig() -> MCRenderPassConfig {
        MCRenderPassConfig(
            renderPass: 0, isPassMasked: passMasked, renderTarget: nil,
            stencilReadMask: 0, stencilReadReference: 0, stencilWriteMask: 0, stencilWriteReference: 0)
    }
    func getMaskingObject() -> MCMaskingObjectInterface? { mask }
    func getScissoringRect() -> MCRectI? { nil }
}

private final class StencilQuadRenderObject: NSObject, MCRenderObjectInterface {
    private let object: MCGraphicsObjectInterface
    private var hidden = false
    init(object: MCGraphicsObjectInterface) { self.object = object }
    func getGraphicsObject() -> MCGraphicsObjectInterface? { object }
    func hasCustomModelMatrix() -> Bool { false }
    func isScreenSpaceCoords() -> Bool { false }
    func getCustomModelMatrix() -> [NSNumber] { [] }
    func getMaskingObject() -> MCMaskingObjectInterface? { nil }
    func setHidden(_ hidden: Bool) { self.hidden = hidden }
    func isHidden() -> Bool { hidden }
}
