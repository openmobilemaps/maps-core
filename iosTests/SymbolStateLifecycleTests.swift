import Foundation
import Metal
import XCTest

@testable import MapCore

final class SymbolStateLifecycleTests: XCTestCase {
    func testSourceReplacementAndRetentionLifecycle() throws {
        let scene = try SymbolTestScene()
        defer { scene.map.destroy() }
        let id = try XCTUnwrap(scene.hit(at: 7.5)?.identifier)
        scene.layer.setFeatureState(id, properties: ["pinned": true.toVectorLayerFeatureValue()])
        try scene.frames()
        scene.layer.reloadLocalDataSource("points", geoJson: SymbolTestScene.points(x: 7.51, name: "Moved"))
        try scene.frames()
        XCTAssertNil(scene.hit(at: 7.5))
        XCTAssertEqual(scene.hit(at: 7.51)?.identifier, id)
        XCTAssertEqual(scene.hit(at: 7.51)?.properties["name"]?.stringVal, "Moved")

        scene.layer.reloadLocalDataSource("points", geoJson: #"{"type":"FeatureCollection","features":[]}"#)
        try scene.frames()
        XCTAssertEqual(scene.hit(at: 7.51)?.identifier, id)
        scene.map.pause()
        scene.map.resume()
        try scene.frames()
        XCTAssertEqual(scene.hit(at: 7.51)?.identifier, id)

        scene.layer.setFeatureState(id, properties: [:])
        try scene.frames()
        XCTAssertNil(scene.hit(at: 7.51))
    }

    func testRetainedSymbolsRespectLayerOrder() throws {
        let scene = try SymbolTestScene(overlap: true)
        defer { scene.map.destroy() }
        XCTAssertEqual(scene.hit(at: 7.5)?.properties["name"]?.stringVal, "Upper")
        let lower = try XCTUnwrap(
            scene.layer.getVisiblePointFeatureContexts(0, sourceLayer: nil)
                .first {
                    $0.featureInfo.properties["name"]?.stringVal == "Lower"
                })
        scene.layer.setFeatureState(lower.featureInfo.identifier, properties: ["pinned": true.toVectorLayerFeatureValue()])
        try scene.frames()
        XCTAssertEqual(scene.hit(at: 7.5)?.properties["name"]?.stringVal, "Upper")
    }

    func testOpacityTransitionKeepsHitTargetAndBecomesIdle() throws {
        let scene = try SymbolTestScene()
        defer { scene.map.destroy() }
        let id = try XCTUnwrap(scene.hit(at: 7.5)?.identifier)
        scene.layer.setFeatureState(id, properties: ["opacity": 0.5.toVectorLayerFeatureValue()])
        for _ in 0..<40 {
            try scene.frames(1)
            XCTAssertEqual(scene.hit(at: 7.5)?.identifier, id)
        }
        _ = scene.callbacks.takeInvalidations()
        try scene.frames(5)
        XCTAssertEqual(scene.callbacks.takeInvalidations(), 0)
        scene.map.removeLayer(scene.layer.asLayerInterface())
        try scene.frames(1)
        XCTAssertNil(scene.hit(at: 7.5))
    }
}

// A real renderer with one in-memory sprite; no network, bundled assets, or custom clock.
private final class SymbolTestScene {
    let context = RenderingContext()
    let map: MCMapInterface
    let layer: MCTiled2dMapVectorLayerInterface
    let callbacks = SymbolTestCallbacks()
    let pass: RenderToImageRenderPass

    init(overlap: Bool = false) throws {
        guard MTLCreateSystemDefaultDevice() != nil else { throw XCTSkip("Metal device required") }
        let scheduler = try XCTUnwrap(MCThreadPoolScheduler.create())
        map = try XCTUnwrap(
            MCMapInterface.create(
                GraphicsFactory(), shaderFactory: ShaderFactory(), renderingContext: context,
                mapConfig: MCMapConfig(mapCoordinateSystem: MCCoordinateSystemFactory.getEpsg3857System()),
                scheduler: scheduler, pixelDensity: 160, is3D: false))
        pass = RenderToImageRenderPass(device: MetalContext.current.device)
        let provider = try SymbolTestProvider()
        let upper = overlap ? #",{"id":"upper","type":"symbol","source":"points","filter":["==",["get","name"],"Upper"],"metadata":{"interactable":true},"layout":{"icon-image":"dot","icon-allow-overlap":true}}"# : ""
        let style =
            #"{"version":8,"sprite":"test://sprite","sources":{"points":{"type":"geojson","data":\#(Self.points(overlap: overlap))}},"layers":[{"id":"lower","type":"symbol","source":"points","transition":{"duration":80},"filter":["!=",["get","name"],"Upper"],"metadata":{"interactable":true,"keep-alive":["boolean",["feature-state","pinned"],false]},"layout":{"icon-image":"dot","icon-allow-overlap":true},"paint":{"icon-opacity":["coalesce",["feature-state","opacity"],1]}}\#(upper)]}"#
        layer = try XCTUnwrap(
            MCTiled2dMapVectorLayerInterface.createExplicitly(
                "symbol-test", styleJson: style, localStyleJson: true, loaders: [], fontLoader: nil,
                localDataProvider: provider, zoomInfoOverrides: nil, symbolDelegate: nil, sourceUrlParams: nil))
        map.setViewportSize(.init(x: 512, y: 320))
        map.setCallbackHandler(callbacks)
        map.resume()
        map.addLayer(layer.asLayerInterface())
        layer.setSelectionDelegate(callbacks)
        map.getCamera()?.move(toCenterPositionZoom: Self.coordinate(7.5), zoom: 100_000, animated: false)
        try frames()
    }

    static func coordinate(_ x: Double) -> MCCoord { .init(systemIdentifier: 4326, x: x, y: 46, z: 0) }

    static func points(x: Double = 7.5, name: String = "Lower", overlap: Bool = false) -> String {
        #"{"type":"FeatureCollection","features":[{"type":"Feature","id":"lower","properties":{"name":"\#(name)"},"geometry":{"type":"Point","coordinates":[\#(x),46]}},{"type":"Feature","id":"upper","properties":{"name":"Upper"},"geometry":{"type":"Point","coordinates":[\#(overlap ? 7.5 : 7.524),46]}}]}"#
    }

    func hit(at x: Double) -> MCVectorLayerFeatureInfo? {
        callbacks.selected = nil
        layer.performClick(Self.coordinate(x))
        return callbacks.selected
    }

    func frames(_ count: Int = 60) throws {
        for _ in 0..<count {
            context.beginFrame()
            map.resetIsInvalidated()
            map.prepare()
            let command = try XCTUnwrap(MetalContext.current.commandQueue.makeCommandBuffer())
            let descriptor = try XCTUnwrap(pass.getRenderpass(size: CGSize(width: 512, height: 320), clearColor: .init(red: 1, green: 1, blue: 1, alpha: 1), outputMode: .color))
            let encoder = try XCTUnwrap(command.makeRenderCommandEncoder(descriptor: descriptor))
            context.encoder = encoder
            context.renderTarget = nil
            map.drawFrame()
            encoder.endEncoding()
            command.commit()
            command.waitUntilCompleted()
            XCTAssertEqual(command.status, .completed)
            Thread.sleep(forTimeInterval: 0.008)
        }
    }
}

private final class SymbolTestProvider: NSObject, MCTiled2dMapVectorLayerLocalDataProviderInterface, @unchecked Sendable {
    let texture: TextureHolder
    init(size: Int = 16) throws {
        texture = try TextureHolder(rgbaData: Data(Array(repeating: [UInt8(0), 150, 0, 255], count: size * size).flatMap { $0 }), width: size, height: size)
        super.init()
    }
    func getStyleJson() -> String? { nil }
    func loadSpriteAsync(_ spriteId: String, url: String, scale: Int32) -> DJFuture<MCTextureLoaderResult> {
        let promise = DJPromise<MCTextureLoaderResult>()
        promise.setValue(.init(data: texture, etag: nil, status: .OK, errorCode: nil, refresh: nil))
        return promise.getFuture()
    }
    func loadSpriteJsonAsync(_ spriteId: String, url: String, scale: Int32) -> DJFuture<MCDataLoaderResult> {
        let promise = DJPromise<MCDataLoaderResult>()
        promise.setValue(.init(data: Data(#"{"dot":{"x":0,"y":0,"width":16,"height":16,"pixelRatio":1}}"#.utf8), etag: nil, status: .OK, errorCode: nil, refresh: nil))
        return promise.getFuture()
    }
    func loadGeojson(_ sourceName: String, url: String) -> DJFuture<MCDataLoaderResult> {
        let promise = DJPromise<MCDataLoaderResult>()
        promise.setValue(.init(data: nil, etag: nil, status: .ERROR_404, errorCode: nil, refresh: nil))
        return promise.getFuture()
    }
}

private final class SymbolTestCallbacks: NSObject, MCMapCallbackInterface, MCTiled2dMapVectorLayerSelectionCallbackInterface, @unchecked Sendable {
    var selected: MCVectorLayerFeatureInfo?
    private let lock = NSLock()
    private var invalidations = 0
    func invalidate() {
        lock.lock()
        invalidations += 1
        lock.unlock()
    }
    func onMapResumed() {}
    func takeInvalidations() -> Int {
        lock.lock()
        defer { lock.unlock() }
        let count = invalidations
        invalidations = 0
        return count
    }
    func didSelectFeature(_ featureInfo: MCVectorLayerFeatureInfo, layerIdentifier: String, coord: MCCoord) -> Bool {
        selected = featureInfo
        return true
    }
    func didMultiSelectLayerFeatures(_ featureInfos: [MCVectorLayerFeatureInfo], layerIdentifier: String, coord: MCCoord) -> Bool { false }
    func didClickBackgroundConfirmed(_ coord: MCCoord) -> Bool { false }
}
