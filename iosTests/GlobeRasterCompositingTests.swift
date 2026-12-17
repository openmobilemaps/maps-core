#if os(macOS)
    import AppKit
    import Metal
    import XCTest

    @testable import MapCore

    final class GlobeRasterCompositingTests: XCTestCase {
        func testGlobeRasterOccludesBuriedMeshAndKeepsElevatedMeshVisible() async throws {
            guard MTLCreateSystemDefaultDevice() != nil else { throw XCTSkip("Metal device required") }
            for maskTiles in [false, true] {
                for meshAltitude in [-5_000.0, 100.0] {
                    let renderer = try MapImageRenderer(
                        outputSize: CGSize(width: 400, height: 400),
                        mapConfig: .init(mapCoordinateSystem: MCCoordinateSystemFactory.getUnitSphereSystem()),
                        is3D: true)
                    let loader = try RasterCompositingLoader(red: [20, 210, 30, 255], green: [20, 210, 30, 255])
                    let style = """
                        {"version":8,"sources":{
                          "surface":{"type":"raster","tiles":["test://lower/{z}/{x}/{y}"],"levels":[4],"underzoom":true,"maskTiles":\(maskTiles)}
                        },"layers":[
                          {"id":"surface","type":"raster","source":"surface"}
                        ]}
                        """
                    // A 200 km square 5 km below or 100 m above the sphere in the local tangent plane.
                    // Center on a raster mesh vertex to expose terrain-only depth bias.
                    // Both windings make the test independent of OBJ face winding.
                    let meshData = Data(
                        """
                        v -1 0 -1
                        v 1 0 -1
                        v 1 0 1
                        v -1 0 1
                        f 1 2 3
                        f 1 3 4
                        f 3 2 1
                        f 4 3 1
                        """
                        .utf8)
                    do {
                        let result = try await renderer.render(timeout: 10) { map in
                            let layer = try XCTUnwrap(
                                MCTiled2dMapVectorLayerInterface.createExplicitly(
                                    "surface", styleJson: style, localStyleJson: true, loaders: [loader],
                                    fontLoader: nil, localDataProvider: nil, zoomInfoOverrides: nil,
                                    symbolDelegate: nil, sourceUrlParams: nil))
                            map.addLayer(layer.asLayerInterface())
                            let mesh = try XCTUnwrap(MCTriangleMeshLayerInterface.create(loader))
                            mesh.add(
                                fromData: MCTriangleMeshDescription(
                                    identifier: "mesh", url: "", format: .OBJ,
                                    position: MCCoord(systemIdentifier: 4326, x: 0, y: 0, z: meshAltitude),
                                    metersPerUnit: 100_000, upAxis: .Y_UP,
                                    color: MCColor(r: 0, g: 0, b: 1, a: 1)),
                                data: meshData)
                            map.addLayer(mesh.asLayerInterface())
                            let camera = try XCTUnwrap(map.getCamera())
                            camera.asMapCamera3d()?
                                .setCameraConfig(
                                    MCCamera3dConfigFactory.getBasicConfig(), durationSeconds: 0,
                                    targetZoom: 20_000_000, targetCoordinate: nil)
                            camera.move(
                                toCenterPositionZoom: MCCoord(systemIdentifier: 4326, x: 0, y: 0, z: 0),
                                zoom: 20_000_000, animated: false)
                        }
                        XCTAssertEqual(result.state, .READY)
                        let cgImage = try XCTUnwrap(result.image.cgImage(forProposedRect: nil, context: nil, hints: nil))
                        var pixels = [UInt8](repeating: 0, count: 400 * 400 * 4)
                        try pixels.withUnsafeMutableBytes { bytes in
                            let context = try XCTUnwrap(
                                CGContext(
                                    data: bytes.baseAddress, width: 400, height: 400,
                                    bitsPerComponent: 8, bytesPerRow: 400 * 4,
                                    space: CGColorSpaceCreateDeviceRGB(),
                                    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue))
                            context.draw(cgImage, in: CGRect(x: 0, y: 0, width: 400, height: 400))
                        }
                        let samples = (195..<205).flatMap { y in (195..<205).map { x in (y * 400 + x) * 4 } }
                        let green = samples.filter { Int(pixels[$0 + 1]) > Int(pixels[$0 + 2]) + 20 }.count
                        let blue = samples.filter { Int(pixels[$0 + 2]) > Int(pixels[$0 + 1]) + 20 }.count
                        if meshAltitude < 0 {
                            XCTAssertGreaterThan(Double(green) / Double(samples.count), 0.99, "maskTiles=\(maskTiles): buried mesh shows through globe raster")
                        } else {
                            XCTAssertGreaterThan(Double(blue) / Double(samples.count), 0.99, "maskTiles=\(maskTiles): elevated mesh is hidden by globe raster")
                        }
                        await renderer.destroy()
                    } catch {
                        await renderer.destroy()
                        throw error
                    }
                }
            }
        }

        func testStackedRastersCompositeInStyleOrderWithoutTerrain() async throws {
            guard MTLCreateSystemDefaultDevice() != nil else { throw XCTSkip("Metal device required") }
            // Different source levels produce different sphere meshes, as in Ridian's
            // hillshading and natural-earth layers. Their chord depths must not compete.
            for maskTiles in [false, true] {
                let renderer = try MapImageRenderer(
                    outputSize: CGSize(width: 400, height: 400),
                    mapConfig: .init(mapCoordinateSystem: MCCoordinateSystemFactory.getUnitSphereSystem()),
                    is3D: true)
                let loader = try RasterCompositingLoader(red: [210, 30, 20, 255], green: [20, 210, 30, 255])
                let style = """
                    {"version":8,"sources":{
                      "lower":{"type":"raster","tiles":["test://lower/{z}/{x}/{y}"],"levels":[2],"underzoom":true,"maskTiles":\(maskTiles)},
                      "upper":{"type":"raster","tiles":["test://upper/{z}/{x}/{y}"],"levels":[1],"underzoom":true,"maskTiles":\(maskTiles)}
                    },"layers":[
                      {"id":"lower","type":"raster","source":"lower"},
                      {"id":"upper","type":"raster","source":"upper"}
                    ]}
                    """
                do {
                    let result = try await renderer.render(timeout: 5) { map in
                        let layer = try XCTUnwrap(
                            MCTiled2dMapVectorLayerInterface.createExplicitly(
                                "compositing", styleJson: style, localStyleJson: true, loaders: [loader],
                                fontLoader: nil, localDataProvider: nil, zoomInfoOverrides: nil,
                                symbolDelegate: nil, sourceUrlParams: nil))
                        map.addLayer(layer.asLayerInterface())
                        let camera = try XCTUnwrap(map.getCamera())
                        camera.asMapCamera3d()?
                            .setCameraConfig(
                                MCCamera3dConfigFactory.getGlobeConfig(200), durationSeconds: 0,
                                targetZoom: 200_000_000, targetCoordinate: nil)
                        camera.move(
                            toCenterPositionZoom: MCCoord(systemIdentifier: 4326, x: 8, y: 47, z: 0),
                            zoom: 200_000_000, animated: false)
                    }
                    XCTAssertEqual(result.state, .READY)
                    let cgImage = try XCTUnwrap(result.image.cgImage(forProposedRect: nil, context: nil, hints: nil))
                    var pixels = [UInt8](repeating: 0, count: 400 * 400 * 4)
                    try pixels.withUnsafeMutableBytes { bytes in
                        let context = try XCTUnwrap(
                            CGContext(
                                data: bytes.baseAddress, width: 400, height: 400,
                                bitsPerComponent: 8, bytesPerRow: 400 * 4,
                                space: CGColorSpaceCreateDeviceRGB(),
                                bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue))
                        context.draw(cgImage, in: CGRect(x: 0, y: 0, width: 400, height: 400))
                    }
                    let samples = (150..<250).flatMap { y in (150..<250).map { x in (y * 400 + x) * 4 } }
                    let green = samples.filter { Int(pixels[$0 + 1]) > Int(pixels[$0]) + 20 }.count
                    XCTAssertGreaterThan(Double(green) / Double(samples.count), 0.99, "maskTiles=\(maskTiles): underlying raster leaked through")
                    await renderer.destroy()
                } catch {
                    await renderer.destroy()
                    throw error
                }
            }
        }
    }

    private final class RasterCompositingLoader: NSObject, MCLoaderInterface, @unchecked Sendable {
        private let lower: TextureHolder
        private let upper: TextureHolder

        init(red: [UInt8], green: [UInt8]) throws {
            lower = try TextureHolder(rgbaData: Data(red), width: 1, height: 1)
            upper = try TextureHolder(rgbaData: Data(green), width: 1, height: 1)
            super.init()
        }

        func loadTexture(_ url: String, etag: String?, generateMipmaps: Bool, premultiplyAlpha: Bool) -> MCTextureLoaderResult {
            .init(data: url.contains("upper") ? upper : lower, etag: nil, status: .OK, errorCode: nil, refresh: nil)
        }

        func loadData(_ url: String, etag: String?) -> MCDataLoaderResult {
            .init(data: nil, etag: nil, status: .ERROR_404, errorCode: nil, refresh: nil)
        }

        func loadDataAsync(_ url: String, etag: String?) -> DJFuture<MCDataLoaderResult> {
            let promise = DJPromise<MCDataLoaderResult>()
            promise.setValue(loadData(url, etag: etag))
            return promise.getFuture()
        }

        func hasCached(_ url: String) -> NSNumber? {
            nil
        }

        func cancel(_ url: String) {}

        func loadTextureAsync(_ url: String, etag: String?, generateMipmaps: Bool, premultiplyAlpha: Bool) -> DJFuture<MCTextureLoaderResult> {
            let promise = DJPromise<MCTextureLoaderResult>()
            promise.setValue(loadTexture(url, etag: etag, generateMipmaps: generateMipmaps, premultiplyAlpha: premultiplyAlpha))
            return promise.getFuture()
        }
    }
#endif
