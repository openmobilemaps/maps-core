import AVFoundation
import AppKit
import CoreGraphics
import CoreServices
import Foundation
import ImageIO
import MapCore
import MapsXR
import MapsXRSharedModule
import Metal

struct OmmRenderCLI {
    nonisolated(unsafe) private static var renderedTileStatistics: [MCTiledSourceStatistics] = []

    static func main() async {
        do {
            let options = try RenderOptions(arguments: CommandLine.arguments)
            MCTiledSourceStatisticsStore.setStatisticsEnabled(options.printTileStatistics)
            let offlineDataset: OfflineTerrainDataset?
            if let directory = options.offlineDirectory, let regionID = options.offlineRegion {
                let store = try OfflineRegionStore(directory: directory)
                let catalog = try await store.cachedCatalog()
                try catalog.validate()
                guard let region = catalog.packages.first(where: { $0.id == regionID }) else {
                    throw RenderCLIError.invalidConfiguration("Offline region is absent from the manifest")
                }
                offlineDataset = try await store.open(region)
            } else {
                offlineDataset = nil
            }
            let (layers, firstStyleRoot) = try await resolveInputs(options)
            let config = try await loadConfig(options)
            let description = try RenderDescription(
                config: config,
                firstStyleRoot: firstStyleRoot,
                layers: layers,
                options: options)

            let outputURL = options.outputURL ?? defaultOutputURL(isVideo: description.isVideo)
            try FileManager.default.createDirectory(
                at: outputURL.deletingLastPathComponent(),
                withIntermediateDirectories: true)

            if description.isVideo {
                let frameCount = try await renderVideo(description, options: options, outputURL: outputURL, offlineDataset: offlineDataset)
                print("Wrote \(outputURL.path)")
                print("frames=\(frameCount) duration=\(description.videoDuration)s framerate=\(description.videoFrameRate)")
            } else {
                let result = try await renderImage(description, options: options, offlineDataset: offlineDataset)
                try writePNG(result.image, to: outputURL)
                print("Wrote \(outputURL.path)")
                print("state=\(result.state)")
                if options.printTileStatistics {
                    for source in renderedTileStatistics {
                        let levels = source.tilesPerLevel.sorted { $0.key.intValue < $1.key.intValue }
                            .map { "z\($0.key)=\($0.value)" }.joined(separator: ",")
                        print("tiles source=\(source.layerName) visible=\(source.visibleTiles) ready=\(source.readyTiles) loading=\(source.loadingTiles) levels=\(levels)")
                    }
                }
            }
        } catch {
            fputs("omm-render failed: \(error)\n", stderr)
            exit(1)
        }
    }

    // MARK: - Rendering

    private static func renderImage(_ description: RenderDescription, options: RenderOptions, offlineDataset: OfflineTerrainDataset?) async throws -> MapImageRenderResult {
        let renderer = try MapImageRenderer(
            outputSize: description.outputSize,
            mapConfig: description.mapConfig,
            pixelsPerInch: description.pixelsPerInch,
            is3D: description.is3d,
            samplingVisualization: description.samplingVisualization)
        defer {
            Task { await renderer.destroy() }
        }
        // Runs before the teardown above, while the sources still hold their reports.
        defer {
            if options.printTileStatistics {
                renderedTileStatistics = MCTiledSourceStatisticsStore.getSourceStatistics()
            }
        }

        if description.is3d {
            try await renderer.prepare { mapInterface in
                try addLayers(description, options: options, offlineDataset: offlineDataset, to: mapInterface)
            }
            if let poseCamera = description.poseCamera {
                try await renderer.prepare { mapInterface in
                    setPoseCamera(mapInterface, camera: poseCamera)
                }
                return try await renderer.render(
                    timeout: description.timeout,
                    clearColor: description.clearColor,
                    outputMode: description.outputMode.imageRenderOutputMode,
                    readinessMode: description.readinessMode,
                    commandBufferTimeout: 600
                ) { mapInterface in
                    setPoseCamera(mapInterface, camera: poseCamera)
                }
            } else if description.camera == nil, let bounds = description.bounds {
                try await renderer.prepare { mapInterface in
                    setOrbitBounds(mapInterface, bounds: bounds, description: description)
                }
                return try await renderer.render(
                    timeout: description.timeout,
                    clearColor: description.clearColor,
                    outputMode: description.outputMode.imageRenderOutputMode,
                    readinessMode: description.readinessMode,
                    commandBufferTimeout: 600
                ) { mapInterface in
                    setOrbitBounds(mapInterface, bounds: bounds, description: description)
                }
            } else {
                let camera = try description.requireCamera()
                if let warmupPitch = description.warmupPitch {
                    print("camera warmup lon=\(camera.center.x) lat=\(camera.center.y) pitch=\(warmupPitch) zoom=\(camera.zoom) bearing=\(camera.bearingDegrees)")
                    try await renderer.prepare { mapInterface in
                        setOrbitCamera(mapInterface, camera: camera.with(pitchDegrees: warmupPitch))
                    }
                }
                print("camera lon=\(camera.center.x) lat=\(camera.center.y) pitch=\(camera.pitchDegrees) zoom=\(camera.zoom) bearing=\(camera.bearingDegrees) verticalDisplacement=\(camera.verticalDisplacement)")
                try await renderer.prepare { mapInterface in
                    setOrbitCamera(mapInterface, camera: camera)
                }
                return try await renderer.render(
                    timeout: description.timeout,
                    clearColor: description.clearColor,
                    outputMode: description.outputMode.imageRenderOutputMode,
                    readinessMode: description.readinessMode,
                    commandBufferTimeout: 600
                ) { mapInterface in
                    setOrbitCamera(mapInterface, camera: camera)
                }
            }
        }

        try await renderer.prepare { mapInterface in
            if let bounds = description.bounds {
                moveMap(mapInterface, to: bounds, paddingPc: description.boundsPaddingPc)
                if let zoom = description.cameraZoomAfterBounds {
                    mapInterface.getCamera()?.setZoom(zoom, animated: false)
                }
                if let bearing = description.bearingAfterBounds {
                    mapInterface.getCamera()?.setRotation(bearing, animated: false)
                }
                mapInterface.invalidate()
            } else {
                let camera = try description.requireCamera()
                mapInterface.getCamera()?
                    .move(
                        toCenterPositionZoom: camera.center,
                        zoom: camera.zoom,
                        animated: false)
                mapInterface.getCamera()?.setRotation(camera.bearingDegrees, animated: false)
                mapInterface.invalidate()
            }
            try addLayers(description, options: options, offlineDataset: offlineDataset, to: mapInterface)
        }
        return try await renderer.render(
            timeout: description.timeout,
            clearColor: description.clearColor,
            outputMode: description.outputMode.imageRenderOutputMode,
            readinessMode: description.readinessMode,
            commandBufferTimeout: 120)
    }

    private static func renderVideo(_ description: RenderDescription, options: RenderOptions, outputURL: URL, offlineDataset: OfflineTerrainDataset?) async throws -> Int {
        let renderer = try MapVideoRenderer(
            outputSize: description.outputSize,
            mapConfig: description.mapConfig,
            pixelsPerInch: description.pixelsPerInch,
            is3D: description.is3d,
            samplingVisualization: description.samplingVisualization)
        defer {
            Task { await renderer.destroy() }
        }

        try await renderer.prepare { mapInterface in
            try addLayers(description, options: options, offlineDataset: offlineDataset, to: mapInterface)
        }

        let frameRate = description.videoFrameRate
        let duration = description.videoDuration
        if let poseCamera = description.poseCamera {
            try await renderer.prepare { mapInterface in
                setPoseCamera(mapInterface, camera: poseCamera)
            }
            _ = try await renderer.renderStreaming(
                duration: 0,
                framerate: 1,
                timeoutPerFrame: description.timeout,
                clearColor: description.clearColor,
                commandBufferTimeout: 600,
                frameRendered: { _ in },
                { mapInterface, _, _ in
                    setPoseCamera(mapInterface, camera: poseCamera)
                })
            let startTime = max(0, min(options.videoStartTime ?? 0, duration))
            let localDuration =
                options.videoFrameCount.map {
                    TimeInterval(max(1, $0)) / max(0.001, frameRate)
                } ?? max(0, duration - startTime)
            let expectedFrameCount =
                options.videoFrameCount
                ?? max(1, Int((localDuration * max(0.001, frameRate)).rounded(.up)))
            let movieWriter = try MovieFrameWriter(
                url: outputURL,
                size: description.outputSize,
                frameCount: expectedFrameCount,
                progress: logMovieWriteProgress)
            do {
                let renderedFrameCount = try await renderer.renderStreaming(
                    duration: localDuration,
                    framerate: frameRate,
                    timeoutPerFrame: description.timeout,
                    clearColor: description.clearColor,
                    commandBufferTimeout: 600,
                    progress: logVideoRenderProgress,
                    frameRendered: { frame in try movieWriter.append(frame) },
                    { mapInterface, _, time in
                        let timeline = min(duration, startTime + time)
                        let turn = duration > 0 ? Float(360 * timeline / duration) : 0
                        setPoseCamera(
                            mapInterface,
                            camera: ResolvedPoseCamera(
                                position: poseCamera.position,
                                yawDegrees: poseCamera.yawDegrees + turn,
                                pitchDegrees: poseCamera.pitchDegrees,
                                rollDegrees: poseCamera.rollDegrees,
                                verticalFovDegrees: poseCamera.verticalFovDegrees))
                    })
                try movieWriter.finish()
                return renderedFrameCount
            } catch {
                movieWriter.cancel()
                throw error
            }
        }

        let keyframes = try description.requireVideoKeyframes()
        for keyframe in keyframes.prefix(1) {
            try await renderer.prepare { mapInterface in
                setOrbitCamera(
                    mapInterface,
                    camera: ResolvedCamera(
                        center: keyframe.center,
                        zoom: keyframe.zoom,
                        bearingDegrees: keyframe.rotationDegrees,
                        pitchDegrees: keyframe.pitchDegrees,
                        verticalDisplacement: keyframe.verticalDisplacement))
            }
        }
        let expectedFrameCount = options.videoFrameCount ?? max(1, Int((max(0, duration - (options.videoStartTime ?? 0)) * max(0.001, frameRate)).rounded(.up)))
        let movieWriter = try MovieFrameWriter(
            url: outputURL,
            size: description.outputSize,
            frameCount: expectedFrameCount,
            progress: logMovieWriteProgress)
        do {
            let renderedFrameCount = try await renderer.renderStreaming(
                cameraKeyframes: keyframes,
                framerate: frameRate,
                duration: duration,
                startTime: options.videoStartTime ?? 0,
                frameCountLimit: options.videoFrameCount,
                timeoutPerFrame: description.timeout,
                clearColor: description.clearColor,
                commandBufferTimeout: 600,
                progress: logVideoRenderProgress
            ) { frame in
                try movieWriter.append(frame)
            }
            try movieWriter.finish()
            return renderedFrameCount
        } catch {
            movieWriter.cancel()
            throw error
        }
    }

    // MARK: - Layers

    private static func addLayers(
        _ description: RenderDescription,
        options: RenderOptions,
        offlineDataset: OfflineTerrainDataset?,
        to mapInterface: MCMapInterface
    ) throws {
        let fixtureLoader = options.fixturesURL.map(FixtureLoader.init(rootURL:))
        let loaders: [MCLoaderInterface]
        if let offlineDataset, let directory = options.offlineDirectory {
            loaders = [offlineDataset.makeLoader(scheduler: mapInterface.getScheduler()!, glyphDirectory: directory.appendingPathComponent("glyphs"))]
        } else {
            loaders = fixtureLoader.map { [$0] } ?? [MCTextureLoader()]
        }
        let fontLoader =
            options.fixturesURL.map {
                MCFontLoader(
                    bundle: .module,
                    resourcePath: $0.appendingPathComponent("fonts", isDirectory: true).path)
            } ?? MCFontLoader(bundle: .module)

        let elevated = description.layers.compactMap { layer -> ElevatedRasterLayerDescription? in
            if case let .elevatedRaster(raster) = layer { return raster }
            return nil
        }
        if let first = elevated.first {
            for raster in elevated.dropFirst() where !first.hasSameTerrainSource(as: raster) {
                throw RenderCLIError.invalidConfiguration(
                    "elevated-raster layers define different DEM sources; use one elevation URL, zoom range, and availability URL")
            }
            if !description.layers.contains(where: { layer in
                if case let .vector(_, _, declaresTerrain, _) = layer { return declaresTerrain }
                return false
            }) {
                let terrainStyle = try first.terrainStyle(tileScaleFactor: description.tileScaleFactor)
                guard
                    let terrainLayer = MCTiled2dMapVectorLayerInterface.createExplicitly(
                        "omm-render-terrain", styleJson: terrainStyle, localStyleJson: true,
                        loaders: loaders, fontLoader: fontLoader, localDataProvider: fixtureLoader,
                        zoomInfoOverrides: nil, symbolDelegate: nil, sourceUrlParams: nil)
                else { throw RenderCLIError.layerCreationFailed("omm-render-terrain") }
                mapInterface.addLayer(terrainLayer.asLayerInterface())
            }
        }

        // The terrain a following mountain-shadow layer lies on.
        var terrain: MountainShadowTerrain?
        var terrainDepthTarget: MCRenderTargetInterface?
        for layer in description.layers {
            switch layer {
                case let .stencil(stencil):
                    try stencil.add(to: mapInterface)
                case let .line(lines):
                    try lines.add(to: mapInterface)
                case let .vector(name, source, _, _):
                    // Matches the vector layer's built-in defaults except for the
                    // zoom level scale factor, which raises the selected tile LOD
                    // for high-resolution output.
                    let zoomInfoOverrides: MCTiled2dMapZoomInfoOverrides? =
                        description.tileScaleFactor == 1
                        ? nil
                        : MCTiled2dMapZoomInfoOverrides(
                            zoomLevelScaleFactor: NSNumber(value: description.tileScaleFactor),
                            numDrawPreviousLayers: nil,
                            numDrawPreviousOrLaterTLayers: nil,
                            adaptScaleToScreen: nil,
                            maskTile: nil,
                            underzoom: nil,
                            overzoom: nil)
                    let styleJson: String
                    let localStyleJson: Bool
                    switch source {
                        case let .url(url):
                            styleJson = url
                            localStyleJson = false
                        case let .local(content):
                            styleJson = content
                            localStyleJson = true
                    }
                    guard
                        let vectorLayer = MCTiled2dMapVectorLayerInterface.createExplicitly(
                            name,
                            styleJson: styleJson,
                            localStyleJson: NSNumber(value: localStyleJson),
                            loaders: loaders,
                            fontLoader: fontLoader,
                            localDataProvider: fixtureLoader,
                            zoomInfoOverrides: zoomInfoOverrides,
                            symbolDelegate: nil,
                            sourceUrlParams: nil)
                    else {
                        throw RenderCLIError.layerCreationFailed(name)
                    }
                    vectorLayer.setGlobalState(description.globalState)
                    for state in description.featureState {
                        vectorLayer.setFeatureState(state.identifier, properties: state.properties)
                    }
                    mapInterface.addLayer(vectorLayer.asLayerInterface())

                case let .raster(raster):
                    let config = try webMercatorConfig(
                        layerName: raster.name,
                        urlFormat: raster.url,
                        minZoomLevel: raster.minZoom,
                        maxZoomLevel: raster.maxZoom,
                        tileScaleFactor: Float(description.tileScaleFactor),
                        zoomInfo: raster.zoomInfo)
                    let rasterLayer =
                        description.outputMode == .sampling
                        ? MCTiled2dMapRasterLayerInterface.create(
                            withSamplingVisualization: config,
                            loaders: loaders)
                        : MCTiled2dMapRasterLayerInterface.create(
                            config,
                            loaders: loaders)
                    guard let rasterLayer else {
                        throw RenderCLIError.layerCreationFailed(raster.name)
                    }
                    rasterLayer.setUseMaskTileGeometry(raster.useMaskTileGeometry)
                    applyTileAvailability(
                        raster.availabilityUrl,
                        fixtureLoader: fixtureLoader,
                        to: rasterLayer)
                    mapInterface.addLayer(rasterLayer.asLayerInterface())

                case let .elevatedRaster(raster):
                    let elevationConfig = try webMercatorConfig(
                        layerName: raster.name + "-elevation",
                        urlFormat: raster.elevationUrl,
                        minZoomLevel: raster.elevationMinZoom,
                        maxZoomLevel: raster.elevationMaxZoom,
                        tileScaleFactor: Float(description.tileScaleFactor),
                        zoomInfo: raster.elevationZoomInfo ?? raster.zoomInfo)
                    let rasterLayer: MCTiled2dMapRasterLayerInterface?
                    var outlineLayer: XRTerrainOutlineLayerInterface?
                    if raster.shadow != nil && (description.outputMode == .sampling || raster.presentation != .rasterOnly) {
                        throw RenderCLIError.invalidConfiguration("combined shadow requires normal output and terrainPresentation raster-only")
                    }
                    if raster.presentation == .outlineOnly {
                        guard description.outputMode != .sampling else {
                            throw RenderCLIError.invalidConfiguration(
                                "outputMode sampling is not available for an outline-only elevated raster")
                        }
                        outlineLayer = XRTerrainOutlineLayerInterface.createDisplacedOutline(
                            elevationConfig, factory: TerrainOutlineMetalFactory())
                        rasterLayer = outlineLayer?.asRasterLayerInterface()
                    } else {
                        guard let rasterUrl = raster.url else {
                            throw RenderCLIError.invalidJSON(
                                "raster-only and mix elevated rasters require url")
                        }
                        let config = try webMercatorConfig(
                            layerName: raster.name,
                            urlFormat: rasterUrl,
                            minZoomLevel: raster.minZoom,
                            maxZoomLevel: raster.maxZoom,
                            tileScaleFactor: Float(description.tileScaleFactor),
                            zoomInfo: raster.zoomInfo)
                        if description.outputMode == .sampling {
                            rasterLayer = MCTiled2dMapRasterLayerInterface.create(
                                withSamplingVisualization: config,
                                loaders: loaders)
                        } else if let shadow = raster.shadow {
                            guard raster.presentation == .rasterOnly else {
                                throw RenderCLIError.invalidConfiguration("combined shadow requires terrainPresentation raster-only")
                            }
                            rasterLayer = try shadow.makeCombinedLayer(imageryConfig: config, loaders: loaders)
                        } else if raster.presentation == .mix {
                            outlineLayer = XRTerrainOutlineLayerInterface.createDisplaced(
                                withOutlineMix: config,
                                loaders: loaders, factory: TerrainOutlineMetalFactory())
                            rasterLayer = outlineLayer?.asRasterLayerInterface()
                        } else {
                            rasterLayer = MCTiled2dMapRasterLayerInterface.create(
                                config,
                                loaders: loaders)
                        }
                    }
                    guard let rasterLayer else {
                        throw RenderCLIError.layerCreationFailed(raster.name)
                    }
                    if let outlineLayer, let context = mapInterface.getRenderingContext() as? RenderingContext,
                        let target = context.getCreateOffscreenRenderTarget("CLI-terrain-depth-" + raster.name)
                    {
                        outlineLayer.setDepthRenderTarget(target)
                        terrainDepthTarget = target
                    }
                    rasterLayer.setUseMaskTileGeometry(raster.useMaskTileGeometry)
                    rasterLayer.set3dSubdivisionFactor(raster.subdivisionFactor)
                    if raster.presentation == .mix, let terrainRasterMix = raster.terrainRasterMix {
                        outlineLayer?.setRasterMix(terrainRasterMix)
                    }
                    if let offlineDataset {
                        rasterLayer.setTileAvailability(try offlineDataset.availability())
                    } else {
                        let availabilityUrl =
                            raster.presentation == .outlineOnly ? raster.terrainAvailabilityUrl : raster.availabilityUrl
                        applyTileAvailability(availabilityUrl, fixtureLoader: fixtureLoader, to: rasterLayer)
                    }
                    mapInterface.addLayer(rasterLayer.asLayerInterface())
                    terrain = MountainShadowTerrain(
                        subdivisionFactor: raster.subdivisionFactor,
                        useMaskTileGeometry: raster.useMaskTileGeometry)

                case let .mountainShadow(shadow):
                    guard let terrain else {
                        throw RenderCLIError.invalidConfiguration(
                            "mountain-shadow must follow the elevated-raster layer it lies on")
                    }
                    let shadowLayer = try shadow.makeLayer(terrain: terrain, loaders: loaders)
                    mapInterface.addLayer(shadowLayer.asLayerInterface())

                case let .solarPath(solarPath):
                    mapInterface.addLayer(try solarPath.makeLayer(fontLoader: fontLoader))

                case let .peak(peak):
                    let source =
                        offlineDataset == nil
                        ? XRVectorTilePeakSource.create(
                            peak.url,
                            sourceLayers: peak.sourceLayers,
                            zoomLevel: peak.zoomLevel,
                            loaders: loaders) : nil
                    let sourceInterface: XRPeakSourceInterface? = offlineDataset.map { $0.makePeakSource() } ?? source?.asPeakSourceInterface()
                    guard let sourceInterface,
                        let peakLayer = XRPeakLayerInterface.create(
                            withGlyphs: sourceInterface,
                            callbacks: PeakCallbacks(
                                nameFont: peak.nameFont,
                                elevationFont: peak.elevationFont,
                                fontSize: peak.fontSize,
                                debugAnchorSize: peak.debugAnchorSize),
                            loaders: loaders,
                            glyphsUrl: peak.glyphsUrl)
                    else {
                        throw RenderCLIError.layerCreationFailed(peak.name)
                    }
                    peakLayer.setDepthTestTarget(terrainDepthTarget)
                    peakLayer.setGroundTypes(peak.groundTypes)
                    source?.setLayer(peakLayer)
                    mapInterface.addLayer(peakLayer.asLayerInterface())
            }
        }
    }

    // MARK: - Camera helpers

    private static func moveMap(_ mapInterface: MCMapInterface, to bounds: MCRectCoord, paddingPc: Float) {
        mapInterface.getCamera()?
            .move(
                toBoundingBox: bounds,
                paddingPc: paddingPc,
                animated: false,
                minZoom: nil,
                maxZoom: nil)
        mapInterface.invalidate()
    }

    private static func configureOrbitCamera(_ mapInterface: MCMapInterface, pitch: Float, verticalDisplacement: Float) {
        if let camera3d = mapInterface.getCamera()?.asMapCamera3d() {
            camera3d.clearPoseCamera()
            camera3d.setCameraMode(.ORBIT)
            let pitchInterpolation = MCCameraInterpolation(stops: [
                MCCameraInterpolationValue(stop: 0.0, value: pitch),
                MCCameraInterpolationValue(stop: 1.0, value: pitch),
            ])
            let displacementInterpolation = MCCameraInterpolation(stops: [
                MCCameraInterpolationValue(stop: 0.0, value: verticalDisplacement),
                MCCameraInterpolationValue(stop: 1.0, value: verticalDisplacement),
            ])
            let config = MCCamera3dConfig(
                key: "map_renderer_orbit",
                allowUserInteraction: false,
                rotationSpeed: nil,
                animationDurationMs: 0,
                minZoom: 200_000_000,
                maxZoom: 1_000,
                pitchInterpolationValues: pitchInterpolation,
                verticalDisplacementInterpolationValues: displacementInterpolation)
            camera3d.setCameraConfig(config, durationSeconds: nil, targetZoom: nil, targetCoordinate: nil)
        }
    }

    private static func setOrbitBounds(_ mapInterface: MCMapInterface, bounds: MCRectCoord, description: RenderDescription) {
        configureOrbitCamera(
            mapInterface, pitch: description.pitchAfterBounds,
            verticalDisplacement: description.verticalDisplacementAfterBounds)
        moveMap(mapInterface, to: bounds, paddingPc: description.boundsPaddingPc)
        if let center = description.centerAfterBounds {
            mapInterface.getCamera()?.move(toCenterPosition: center, animated: false)
        }
        if let zoom = description.cameraZoomAfterBounds {
            mapInterface.getCamera()?.setZoom(zoom, animated: false)
        }
        mapInterface.getCamera()?.setRotation(description.bearingAfterBounds ?? 0, animated: false)
        mapInterface.invalidate()
    }

    private static func setOrbitCamera(_ mapInterface: MCMapInterface, camera: ResolvedCamera) {
        configureOrbitCamera(mapInterface, pitch: camera.pitchDegrees, verticalDisplacement: camera.verticalDisplacement)
        mapInterface.getCamera()?
            .move(
                toCenterPositionZoom: camera.center,
                zoom: camera.zoom,
                animated: false)
        mapInterface.getCamera()?.setRotation(camera.bearingDegrees, animated: false)
        mapInterface.invalidate()
    }

    /// Attaches a TAV availability index, the same file a style source names with
    /// "availabilityUrl". Set `maxZoom` to the deepest the source reaches anywhere; the
    /// index then decides per tile what actually exists.
    private static func applyTileAvailability(
        _ urlString: String?,
        fixtureLoader: FixtureLoader?,
        to layer: MCTiled2dMapRasterLayerInterface
    ) {
        guard let urlString else { return }
        let data: Data?
        if let fixtureLoader {
            data = fixtureLoader.loadData(urlString, etag: nil).data
        } else if let url = URL(string: urlString) {
            data = try? Data(contentsOf: url)
        } else {
            data = nil
        }
        guard let data else { return }
        guard let index = MCTavIndexInterface.parse(data) else { return }
        layer.setTileAvailability(index)
    }

    private static func setPoseCamera(_ mapInterface: MCMapInterface, camera: ResolvedPoseCamera) {
        mapInterface.getCamera()?.asMapCamera3d()?
            .setPoseCamera(
                camera.position,
                yawDegrees: camera.yawDegrees,
                pitchDegrees: camera.pitchDegrees,
                rollDegrees: camera.rollDegrees,
                verticalFovDegrees: camera.verticalFovDegrees)
        mapInterface.invalidate()
    }

    private static func webMercatorConfig(
        layerName: String,
        urlFormat: String,
        minZoomLevel: Int32,
        maxZoomLevel: Int32,
        tileScaleFactor: Float = 1.0,
        zoomInfo description: RasterZoomInfoDescription? = nil
    ) throws -> MCTiled2dMapLayerConfig {
        let zoomInfo = MCTiled2dMapZoomInfo(
            zoomLevelScaleFactor: (description?.zoomLevelScaleFactor ?? 1.0) * tileScaleFactor,
            numDrawPreviousLayers: description?.numDrawPreviousLayers ?? 0,
            numDrawPreviousOrLaterTLayers: description?.numDrawPreviousOrLaterTLayers ?? 0,
            adaptScaleToScreen: description?.adaptScaleToScreen ?? false,
            maskTile: description?.maskTile ?? true,
            underzoom: description?.underzoom ?? true,
            overzoom: description?.overzoom ?? true)
        guard
            let config = MCDefaultTiled2dMapLayerConfigs.webMercatorCustom(
                layerName,
                urlFormat: urlFormat,
                zoomInfo: zoomInfo,
                minZoomLevel: minZoomLevel,
                maxZoomLevel: maxZoomLevel)
        else {
            throw RenderCLIError.layerCreationFailed(layerName)
        }
        return config
    }

    // MARK: - Logging

    private static func logVideoRenderProgress(_ progress: MapVideoRenderProgress) {
        let logEveryFrame = ProcessInfo.processInfo.environment["OMM_MAP_VIDEO_PROFILE"] == "1"
        switch progress.phase {
            case .started:
                print("[VideoRender] started frames=\(progress.frameCount) duration=\(String(format: "%.2f", progress.duration))s")
            case .frameStarted:
                if logEveryFrame || progress.frameIndex == 0 {
                    print("[VideoRender] frame \(progress.frameIndex + 1)/\(progress.frameCount) start t=\(String(format: "%.2f", progress.time))s progress=\(String(format: "%.1f", progress.fractionComplete * 100))%")
                }
            case .frameFinished:
                let shouldLog = logEveryFrame || progress.frameIndex == progress.frameCount - 1 || progress.frameIndex % max(1, progress.frameCount / 20) == 0
                if shouldLog {
                    let state = progress.state.map { "\($0)" } ?? "-"
                    print("[VideoRender] frame \(progress.frameIndex + 1)/\(progress.frameCount) done t=\(String(format: "%.2f", progress.time))s state=\(state) progress=\(String(format: "%.1f", progress.fractionComplete * 100))%")
                }
            case .finished:
                print("[VideoRender] finished frames=\(progress.frameCount) progress=100.0%")
        }
        fflush(stdout)
    }

    private static func logMovieWriteProgress(_ frameIndex: Int, _ frameCount: Int) {
        if frameIndex == 0 {
            print("[VideoEncode] started frames=\(frameCount)")
        }
        let shouldLog = frameIndex == frameCount - 1 || frameIndex % max(1, frameCount / 20) == 0
        if shouldLog {
            let fraction = Double(frameIndex + 1) / Double(max(1, frameCount))
            print("[VideoEncode] frame \(frameIndex + 1)/\(frameCount) progress=\(String(format: "%.1f", fraction * 100))%")
        }
        if frameIndex == frameCount - 1 {
            print("[VideoEncode] finished frames=\(frameCount)")
        }
        fflush(stdout)
    }

}

// MARK: - JSON inputs

/// A `--style`, `--layer` or `--config` argument: inline JSON (starts with
/// `{`), an http(s) URL, or a file path.
private enum JSONInput {
    case inline(String)
    case url(URL)
    case file(URL)

    init(argument: String, option: String) throws {
        let trimmed = argument.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.hasPrefix("{") {
            self = .inline(trimmed)
        } else if let url = URL(string: trimmed),
            let scheme = url.scheme?.lowercased(),
            ["http", "https", "fixture", "local"].contains(scheme)
        {
            guard !url.absoluteString.isEmpty else {
                throw RenderCLIError.invalidValue(option)
            }
            self = .url(url)
        } else {
            self = .file(URL(fileURLWithPath: trimmed))
        }
    }

    func loadContent(fixturesURL: URL? = nil) async throws -> String {
        switch self {
            case let .inline(content):
                return content
            case let .url(url):
                let data: Data
                if let fixturesURL {
                    let result = FixtureLoader(rootURL: fixturesURL).loadData(url.absoluteString, etag: nil)
                    guard result.status == .OK, let fixtureData = result.data else {
                        throw RenderCLIError.invalidJSON("fixture for \(url) was not found")
                    }
                    data = fixtureData
                } else {
                    (data, _) = try await URLSession.shared.data(from: url)
                }
                guard let content = String(data: data, encoding: .utf8) else {
                    throw RenderCLIError.invalidJSON("content at \(url) is not valid UTF-8")
                }
                return content
            case let .file(fileURL):
                let data = try Data(contentsOf: fileURL)
                guard let content = String(data: data, encoding: .utf8) else {
                    throw RenderCLIError.invalidJSON("file \(fileURL.path) is not valid UTF-8")
                }
                return content
        }
    }

    func loadObject(fixturesURL: URL? = nil) async throws -> [String: Any] {
        let content = try await loadContent(fixturesURL: fixturesURL)
        guard let data = content.data(using: .utf8),
            let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any]
        else {
            throw RenderCLIError.invalidJSON("expected a JSON object")
        }
        return json
    }
}

// MARK: - Layer descriptions

/// The source of a vector layer's style: a URL the layer loads itself, or
/// local style JSON content.
private enum VectorStyleSource {
    case url(String)
    case local(String)
}

private struct RasterLayerDescription {
    let name: String
    let url: String
    let minZoom: Int32
    let maxZoom: Int32
    let availabilityUrl: String?
    let zoomInfo: RasterZoomInfoDescription?
    let useMaskTileGeometry: Bool
}

private enum ElevatedRasterPresentation: String {
    case rasterOnly = "raster-only"
    case outlineOnly = "outline-only"
    case mix
}

private struct ElevatedRasterLayerDescription {
    let name: String
    let url: String?
    let minZoom: Int32
    let maxZoom: Int32
    let elevationUrl: String
    let elevationMinZoom: Int32
    let elevationMaxZoom: Int32
    let subdivisionFactor: Int32
    let availabilityUrl: String?
    let elevationAvailabilityUrl: String?
    let presentation: ElevatedRasterPresentation
    let terrainRasterMix: Float?
    let zoomInfo: RasterZoomInfoDescription?
    let elevationZoomInfo: RasterZoomInfoDescription?
    let useMaskTileGeometry: Bool
    let shadow: MountainShadowLayerDescription?

    var terrainAvailabilityUrl: String? {
        elevationAvailabilityUrl ?? availabilityUrl
    }

    func hasSameTerrainSource(as other: Self) -> Bool {
        elevationUrl == other.elevationUrl && elevationMinZoom == other.elevationMinZoom
            && elevationMaxZoom == other.elevationMaxZoom
            && terrainAvailabilityUrl == other.terrainAvailabilityUrl
            && (elevationZoomInfo ?? zoomInfo) == (other.elevationZoomInfo ?? other.zoomInfo)
    }

    func terrainStyle(tileScaleFactor: Double) throws -> String {
        let zoom = elevationZoomInfo ?? zoomInfo
        var source: [String: Any] = [
            "type": "raster-dem", "tiles": [elevationUrl], "encoding": "terrarium",
            "minzoom": elevationMinZoom, "maxzoom": elevationMaxZoom,
            "zoomLevelScaleFactor": (zoom?.zoomLevelScaleFactor ?? 1) * Float(tileScaleFactor),
            "adaptScaleToScreen": zoom?.adaptScaleToScreen ?? false,
            "underzoom": zoom?.underzoom ?? true, "overzoom": zoom?.overzoom ?? true,
        ]
        if let terrainAvailabilityUrl {
            source["availabilityUrl"] = terrainAvailabilityUrl
        } else if elevationUrl.hasPrefix("offline-terrain://") {
            source["availabilityUrl"] = "offline-terrain://availability"
        }
        let style: [String: Any] = [
            "version": 8, "sources": ["terrain": source],
            "terrain": ["source": "terrain", "exaggeration": 1], "layers": [],
        ]
        let data = try JSONSerialization.data(withJSONObject: style)
        return String(decoding: data, as: UTF8.self)
    }
}

private struct RasterZoomInfoDescription: Equatable {
    let zoomLevelScaleFactor: Float
    let numDrawPreviousLayers: Int32
    let numDrawPreviousOrLaterTLayers: Int32
    let adaptScaleToScreen: Bool
    let maskTile: Bool
    let underzoom: Bool
    let overzoom: Bool

    static func from(_ value: Any?, key: String) throws -> RasterZoomInfoDescription? {
        guard let value else { return nil }
        guard let json = value as? [String: Any] else {
            throw RenderCLIError.invalidJSON("\(key) must be an object")
        }
        func number(_ name: String, default defaultValue: Double) -> Double {
            (json[name] as? NSNumber)?.doubleValue ?? defaultValue
        }
        func boolean(_ name: String, default defaultValue: Bool) -> Bool {
            (json[name] as? Bool) ?? defaultValue
        }
        return RasterZoomInfoDescription(
            zoomLevelScaleFactor: Float(number("zoomLevelScaleFactor", default: 1.0)),
            numDrawPreviousLayers: Int32(number("numDrawPreviousLayers", default: 0)),
            numDrawPreviousOrLaterTLayers: Int32(number("numDrawPreviousOrLaterTLayers", default: 0)),
            adaptScaleToScreen: boolean("adaptScaleToScreen", default: false),
            maskTile: boolean("maskTile", default: true),
            underzoom: boolean("underzoom", default: true),
            overzoom: boolean("overzoom", default: true))
    }
}

/// Style and icons for the peak layer. The CLI checks placement, so no icons are supplied and the
/// labels draw as pill and text alone.
private final class PeakCallbacks: NSObject, XRPeakLayerCallbackInterface {
    private let nameFont: String
    private let elevationFont: String
    private let fontSize: Float
    private let debugAnchorSize: Float

    init(nameFont: String, elevationFont: String, fontSize: Float, debugAnchorSize: Float) {
        self.nameFont = nameFont
        self.elevationFont = elevationFont
        self.fontSize = fontSize
        self.debugAnchorSize = debugAnchorSize
        super.init()
    }

    func getStyle() -> XRPeakLayerStyle {
        XRPeakLayerStyle(
            nameFont: nameFont,
            elevationFont: elevationFont,
            fontSize: fontSize,
            pillColor: MCColor(r: 1, g: 1, b: 1, a: 1),
            pillBorderColor: MCColor(r: 0.85, g: 0.85, b: 0.85, a: 1),
            pillBorderWidth: 1,
            textColor: MCColor(r: 0.38, g: 0.38, b: 0.38, a: 1),
            lineColor: MCColor(r: 1, g: 1, b: 1, a: 1),
            lineShadowColor: MCColor(r: 0, g: 0, b: 0, a: 0.3),
            debugAnchorSize: debugAnchorSize,
            selectedPillColor: nil,
            selectedPillBorderColor: nil,
            selectedTextColor: nil,
            selectedLineColor: nil,
            selectedLineShadowColor: nil,
            touchStatePillColor: nil)
    }

    func getIcon(_ type: String) -> (any MCTextureHolderInterface)? { nil }

    func onPeakClick(_ peak: XRPeakInfo) -> Bool { false }
}

private struct PeakLayerDescription {
    let name: String
    let url: String
    let sourceLayers: [String]
    let zoomLevel: Int32
    let glyphsUrl: String
    let nameFont: String
    let elevationFont: String
    let fontSize: Float
    let debugAnchorSize: Float
    let groundTypes: [String]
}

/// One layer of the map, in draw order. Built from a `--layer` JSON object
/// (`type`: `vector`, `line`, `raster`, `elevated-raster`, `peak` or `solar-path`) or from the `--style`
/// shortcut (which is a vector layer). Native lines use `line`; styled GeoJSON
/// annotations use a `vector` layer.
private enum LayerDescription {
    /// `drawsRaster` is false only for a style known to have no raster or raster-dem source; a style
    /// URL that was not loaded up front counts as drawing raster.
    case vector(name: String, source: VectorStyleSource, declaresTerrain: Bool, drawsRaster: Bool)
    case line(LineLayerDescription)
    case stencil(StencilLayerDescription)
    case raster(RasterLayerDescription)
    case elevatedRaster(ElevatedRasterLayerDescription)
    case solarPath(SolarLayerDescription)

    var isSolarPath: Bool {
        if case .solarPath = self {
            return true
        }
        return false
    }

    case peak(PeakLayerDescription)
    case mountainShadow(MountainShadowLayerDescription)

    var isMountainShadow: Bool {
        if case .mountainShadow = self {
            return true
        }
        return false
    }

    static func from(layerJson json: [String: Any], index: Int) throws -> LayerDescription {
        func doubleValue(_ value: Any?) -> Double? {
            (value as? NSNumber)?.doubleValue
        }
        func unitFactor(_ value: Any?, key: String) throws -> Float? {
            guard let value else { return nil }
            guard let number = value as? NSNumber else {
                throw RenderCLIError.invalidJSON("\(key) must be a number")
            }
            let factor = number.floatValue
            guard factor.isFinite, (0...1).contains(factor) else {
                throw RenderCLIError.invalidJSON("\(key) must be between 0 and 1")
            }
            return factor
        }
        func elevatedRasterPresentation(
            _ value: Any?, terrainRasterMix: Float?
        ) throws -> ElevatedRasterPresentation {
            guard let value else { return terrainRasterMix == nil ? .rasterOnly : .mix }
            guard let rawValue = value as? String,
                let presentation = ElevatedRasterPresentation(rawValue: rawValue)
            else {
                throw RenderCLIError.invalidJSON(
                    "terrainPresentation must be raster-only, outline-only, or mix")
            }
            if presentation == .mix, terrainRasterMix == nil {
                throw RenderCLIError.invalidJSON("terrainPresentation mix requires terrainRasterMix")
            }
            if presentation != .mix, terrainRasterMix != nil {
                throw RenderCLIError.invalidJSON(
                    "terrainRasterMix requires terrainPresentation mix")
            }
            return presentation
        }
        guard let type = json["type"] as? String else {
            throw RenderCLIError.invalidJSON("layer requires a type (vector, line, raster, elevated-raster, peak, solar-path, mountain-shadow)")
        }
        let name = (json["name"] as? String) ?? "layer-\(index)-\(type)"
        switch type {
            case "vector":
                if let styleUrl = json["styleUrl"] as? String {
                    return .vector(name: name, source: .url(styleUrl), declaresTerrain: false, drawsRaster: true)
                }
                if let style = json["style"] as? [String: Any],
                    let data = try? JSONSerialization.data(withJSONObject: style),
                    let content = String(data: data, encoding: .utf8)
                {
                    return .vector(
                        name: name, source: .local(content), declaresTerrain: Self.hasTerrain(style), drawsRaster: Self.hasRasterSource(style))
                }
                throw RenderCLIError.invalidJSON("vector layer requires styleUrl or an inline style object")
            case "stencil":
                return .stencil(try JSONDecoder().decode(StencilLayerDescription.self, from: JSONSerialization.data(withJSONObject: json)))
            case "line":
                return .line(try JSONDecoder().decode(LineLayerDescription.self, from: JSONSerialization.data(withJSONObject: json)))
            case "raster":
                guard let url = json["url"] as? String else {
                    throw RenderCLIError.invalidJSON("raster layer requires url")
                }
                return .raster(
                    RasterLayerDescription(
                        name: name,
                        url: url,
                        minZoom: Int32(doubleValue(json["minZoom"]) ?? 0),
                        maxZoom: Int32(doubleValue(json["maxZoom"]) ?? 20),
                        availabilityUrl: json["availabilityUrl"] as? String,
                        zoomInfo: try RasterZoomInfoDescription.from(json["zoomInfo"], key: "zoomInfo"),
                        useMaskTileGeometry: json["useMaskTileGeometry"] as? Bool ?? true))
            case "elevated-raster":
                guard let elevationUrl = json["elevationUrl"] as? String else {
                    throw RenderCLIError.invalidJSON("elevated-raster layer requires elevationUrl")
                }
                let rasterMix = try unitFactor(json["terrainRasterMix"], key: "terrainRasterMix")
                let presentation = try elevatedRasterPresentation(
                    json["terrainPresentation"], terrainRasterMix: rasterMix)
                let url = json["url"] as? String
                if presentation != .outlineOnly, url == nil {
                    throw RenderCLIError.invalidJSON(
                        "raster-only and mix elevated rasters require url")
                }
                if let shadow = json["shadow"], !(shadow is [String: Any]) {
                    throw RenderCLIError.invalidJSON("elevated-raster shadow must be an object")
                }
                let subdivisionFactor: Int32
                if let value = json["subdivisionFactor"] {
                    guard let number = value as? NSNumber, CFGetTypeID(number) != CFBooleanGetTypeID(),
                        let factor = Int32(exactly: number.doubleValue), (0...9).contains(factor)
                    else {
                        throw RenderCLIError.invalidJSON("subdivisionFactor must be an integer from 0 through 9")
                    }
                    subdivisionFactor = factor
                } else {
                    subdivisionFactor = 5
                }
                return .elevatedRaster(
                    ElevatedRasterLayerDescription(
                        name: name,
                        url: url,
                        minZoom: Int32(doubleValue(json["minZoom"]) ?? 0),
                        maxZoom: Int32(doubleValue(json["maxZoom"]) ?? 20),
                        elevationUrl: elevationUrl,
                        elevationMinZoom: Int32(doubleValue(json["elevationMinZoom"]) ?? 0),
                        elevationMaxZoom: Int32(doubleValue(json["elevationMaxZoom"]) ?? 17),
                        subdivisionFactor: subdivisionFactor,
                        availabilityUrl: json["availabilityUrl"] as? String,
                        elevationAvailabilityUrl: json["elevationAvailabilityUrl"] as? String,
                        presentation: presentation,
                        terrainRasterMix: rasterMix,
                        zoomInfo: try RasterZoomInfoDescription.from(json["zoomInfo"], key: "zoomInfo"),
                        elevationZoomInfo: try RasterZoomInfoDescription.from(
                            json["elevationZoomInfo"], key: "elevationZoomInfo"),
                        useMaskTileGeometry: json["useMaskTileGeometry"] as? Bool ?? true,
                        shadow: try (json["shadow"] as? [String: Any])
                            .map {
                                try MountainShadowLayerDescription(json: $0, name: name + " shadow")
                            }))
            case "solar-path":
                return .solarPath(try SolarLayerDescription(json: json))
            case "mountain-shadow":
                return .mountainShadow(try MountainShadowLayerDescription(json: json, name: name))
            case "peak":
                guard let url = json["url"] as? String, let glyphsUrl = json["glyphsUrl"] as? String else {
                    throw RenderCLIError.invalidJSON("peak layer requires url and glyphsUrl")
                }
                return .peak(
                    PeakLayerDescription(
                        name: name,
                        url: url,
                        sourceLayers: (json["sourceLayers"] as? [String]) ?? [(json["sourceLayer"] as? String) ?? "peaks"],
                        zoomLevel: Int32(doubleValue(json["zoom"]) ?? 9),
                        glyphsUrl: glyphsUrl,
                        nameFont: (json["nameFont"] as? String) ?? "Inter-Bold",
                        elevationFont: (json["elevationFont"] as? String) ?? "Inter-Regular",
                        fontSize: Float(doubleValue(json["fontSize"]) ?? 20),
                        debugAnchorSize: Float(doubleValue(json["debugAnchorSize"]) ?? 0),
                        groundTypes: (json["groundTypes"] as? [String]) ?? ["city"]))
            default:
                throw RenderCLIError.invalidJSON(
                    "unknown layer type \(type); expected vector, line, raster, elevated-raster, peak, solar-path or mountain-shadow")
        }
    }

    var supportsSamplingVisualization: Bool {
        switch self {
            case .raster, .elevatedRaster:
                return true
            case let .vector(_, _, _, drawsRaster):
                // The sampling shaders replace raster draws only; vector features keep their colors.
                return drawsRaster
            case .peak, .line, .stencil, .mountainShadow:
                return false
            case .solarPath:
                return false
        }
    }

    static func hasRasterSource(_ style: [String: Any]) -> Bool {
        guard let sources = style["sources"] as? [String: Any] else { return false }
        return sources.values.contains { source in
            let type = (source as? [String: Any])?["type"] as? String
            return type == "raster" || type == "raster-dem"
        }
    }

    static func hasTerrain(_ style: [String: Any]) -> Bool {
        guard let terrain = style["terrain"] as? [String: Any],
            let sourceName = terrain["source"] as? String,
            let sources = style["sources"] as? [String: Any],
            let source = sources[sourceName] as? [String: Any]
        else { return false }
        return source["type"] as? String == "raster-dem"
    }
}

// MARK: - Render description

private enum RenderOutputMode: String {
    case color
    case sampling
    case depth
    case depthLog
    case depthContours

    var imageRenderOutputMode: MapImageRenderOutputMode {
        switch self {
            case .color, .sampling:
                return .color
            case .depth:
                return .depth
            case .depthLog:
                return .depthLog
            case .depthContours:
                return .depthContours
        }
    }

    var isDepthVisualization: Bool {
        switch self {
            case .depth, .depthLog, .depthContours:
                return true
            case .color, .sampling:
                return false
        }
    }
}

private struct ResolvedCamera {
    let center: MCCoord
    let zoom: Double
    let bearingDegrees: Float
    let pitchDegrees: Float
    let verticalDisplacement: Float

    func with(pitchDegrees: Float) -> ResolvedCamera {
        ResolvedCamera(
            center: center,
            zoom: zoom,
            bearingDegrees: bearingDegrees,
            pitchDegrees: pitchDegrees,
            verticalDisplacement: verticalDisplacement)
    }
}

private struct ResolvedPoseCamera {
    let position: MCCoord
    let yawDegrees: Float
    let pitchDegrees: Float
    let rollDegrees: Float
    let verticalFovDegrees: Float
}

/// The resolved render configuration. Values come from, in order of
/// precedence: CLI flags, the `--config` JSON, and — for the camera only —
/// the standard MapLibre root properties (center, zoom, bearing, pitch) of
/// the first `--style` input.
private struct RenderDescription {
    /// Grayscale sampling codes of the selected metric; nil unless outputMode is sampling.
    var samplingVisualization: SamplingVisualizationSettings? {
        guard outputMode == .sampling else { return nil }
        let settings = SamplingVisualizationSettings(metric: samplingMetric, tileBorders: samplingTileBorders, meshLines: samplingMeshLines)
        settings.strongestDirection = samplingStrongestDirection
        settings.tileIdentifiers = samplingTileIdentifiers
        return settings
    }

    /// Web-mercator scale denominator of style zoom level 0.
    static let zoomLevel0Scale = 559_082_264.028717

    let layers: [LayerDescription]
    let outputSize: CGSize
    let pixelsPerInch: Float?
    let timeout: TimeInterval
    let is3d: Bool
    let camera: ResolvedCamera?
    let poseCamera: ResolvedPoseCamera?
    let cameraZoomAfterBounds: Double?
    let bearingAfterBounds: Float?
    let pitchAfterBounds: Float
    let verticalDisplacementAfterBounds: Float
    let centerAfterBounds: MCCoord?
    let warmupPitch: Float?
    let bounds: MCRectCoord?
    let boundsPaddingPc: Float
    let clearColor: MTLClearColor
    let outputMode: RenderOutputMode
    let samplingMetric: SamplingVisualizationSettings.Metric
    let samplingTileBorders: Bool
    let samplingMeshLines: Bool
    let samplingStrongestDirection: Bool
    let samplingTileIdentifiers: Bool
    let readinessMode: MapImageRenderReadinessMode
    let tileScaleFactor: Double
    let isVideo: Bool
    let videoKeyframes: [MapVideoCameraKeyframe]
    let videoDuration: TimeInterval
    let videoFrameRate: Double
    let globalState: [String: MCVectorLayerFeatureInfoValue]
    let featureState: [(identifier: String, properties: [String: MCVectorLayerFeatureInfoValue])]

    var mapConfig: MCMapConfig {
        is3d
            ? MCMapConfig(mapCoordinateSystem: MCCoordinateSystemFactory.getUnitSphereSystem())
            : MCMapConfig(mapCoordinateSystem: MCCoordinateSystemFactory.getEpsg3857System())
    }

    func requireCamera() throws -> ResolvedCamera {
        guard let camera else {
            throw RenderCLIError.invalidConfiguration("no camera: provide config camera, style center/zoom, or --center/--zoom")
        }
        return camera
    }

    func requireVideoKeyframes() throws -> [MapVideoCameraKeyframe] {
        guard !videoKeyframes.isEmpty else {
            throw RenderCLIError.invalidConfiguration("no video keyframes: provide config video.keyframes or a camera for a static video")
        }
        return videoKeyframes
    }

    init(
        config: [String: Any],
        firstStyleRoot: [String: Any]?,
        layers: [LayerDescription],
        options: RenderOptions
    ) throws {
        let epsg4326 = MCCoordinateSystemIdentifiers.epsg4326()

        func coord(_ lonLat: [Double]) -> MCCoord {
            MCCoord(systemIdentifier: epsg4326, x: lonLat[0], y: lonLat[1], z: lonLat.count >= 3 ? lonLat[2] : 0)
        }
        func coord3(_ lonLatAlt: [Double]) -> MCCoord {
            MCCoord(systemIdentifier: epsg4326, x: lonLatAlt[0], y: lonLatAlt[1], z: lonLatAlt[2])
        }
        func doubleValue(_ value: Any?) -> Double? {
            (value as? NSNumber)?.doubleValue
        }
        func doubleList(_ value: Any?) -> [Double]? {
            (value as? [Any])?.compactMap { ($0 as? NSNumber)?.doubleValue }
        }
        func parseOutputMode(_ value: Any?) throws -> RenderOutputMode? {
            guard let value else {
                return nil
            }
            guard let string = value as? String else {
                throw RenderCLIError.invalidConfiguration("outputMode must be a string")
            }
            guard let mode = RenderOutputMode(rawValue: string) else {
                throw RenderCLIError.invalidConfiguration("outputMode must be color, sampling, depth, depthLog or depthContours")
            }
            return mode
        }
        func cameraZoom(styleZoom: Double) -> Double {
            RenderDescription.zoomLevel0Scale / pow(2.0, styleZoom)
        }
        func stateValue(_ value: Any) throws -> MCVectorLayerFeatureInfoValue {
            if let value = value as? String {
                return value.toVectorLayerFeatureValue()
            }
            if let value = value as? NSNumber {
                if CFGetTypeID(value) == CFBooleanGetTypeID() {
                    return value.boolValue.toVectorLayerFeatureValue()
                }
                return value.doubleValue.toVectorLayerFeatureValue()
            }
            if let values = value as? [String] {
                return values.toVectorLayerFeatureValue()
            }
            if let values = value as? [NSNumber] {
                return values.map(\.doubleValue).toVectorLayerFeatureValue()
            }
            throw RenderCLIError.invalidJSON("unsupported state value \(value)")
        }
        func stateProperties(_ value: Any?) throws -> [String: MCVectorLayerFeatureInfoValue] {
            guard let dictionary = value as? [String: Any] else {
                return [:]
            }
            return try dictionary.mapValues(stateValue)
        }

        self.layers = layers
        let width = options.width ?? doubleValue(config["width"]).map { Int($0) } ?? 1024
        let height = options.height ?? doubleValue(config["height"]).map { Int($0) } ?? 768
        outputSize = CGSize(width: width, height: height)
        pixelsPerInch = doubleValue(config["pixelsPerInch"]).map { Float($0) }
        timeout = options.timeout ?? doubleValue(config["timeout"]) ?? 30
        is3d = options.is3d ?? (config["is3d"] as? Bool) ?? false
        tileScaleFactor = options.tileScaleFactor ?? doubleValue(config["tileScaleFactor"]) ?? 1.0
        if layers.contains(where: \.isSolarPath), !is3d {
            throw RenderCLIError.invalidConfiguration("solar-path requires is3d=true")
        }
        if layers.contains(where: \.isMountainShadow), !is3d {
            throw RenderCLIError.invalidConfiguration("mountain-shadow requires is3d=true")
        }

        // Camera: CLI > config camera > style root (standard MapLibre props)
        let configCamera = config["camera"] as? [String: Any]
        let isPoseCamera = (configCamera?["mode"] as? String) == "pose"
        var center: MCCoord?
        if let optionCenter = options.center {
            center = coord(optionCenter)
        } else if let configCenter = doubleList(configCamera?["center"]), configCenter.count >= 2 {
            center = coord(configCenter)
        } else if let styleCenter = doubleList(firstStyleRoot?["center"]), styleCenter.count >= 2 {
            center = coord(styleCenter)
        }

        var zoom: Double?
        if let rawZoom = options.cameraZoom ?? doubleValue(configCamera?["cameraZoom"]) {
            zoom = rawZoom
        } else if let styleZoom = options.zoomLevel
            ?? doubleValue(configCamera?["zoom"])
            ?? doubleValue(firstStyleRoot?["zoom"])
        {
            zoom = cameraZoom(styleZoom: styleZoom)
        }

        let bearing =
            options.bearing
            ?? doubleValue(configCamera?["bearing"]).map { Float($0) }
            ?? doubleValue(firstStyleRoot?["bearing"]).map { Float($0) }
            ?? 0
        let pitch =
            options.pitch
            ?? doubleValue(configCamera?["pitch"]).map { Float($0) }
            ?? doubleValue(firstStyleRoot?["pitch"]).map { Float($0) }
            ?? 0
        let verticalDisplacement =
            options.verticalDisplacement
            ?? doubleValue(configCamera?["verticalDisplacement"]).map { Float($0) }
            ?? 0

        pitchAfterBounds = pitch
        verticalDisplacementAfterBounds = verticalDisplacement
        centerAfterBounds = options.center != nil || configCamera?["center"] != nil ? center : nil

        if let center, let zoom, !isPoseCamera {
            camera = ResolvedCamera(
                center: center,
                zoom: zoom,
                bearingDegrees: bearing,
                pitchDegrees: pitch,
                verticalDisplacement: verticalDisplacement)
        } else {
            camera = nil
        }
        if isPoseCamera {
            guard let positionValues = doubleList(configCamera?["position"]), positionValues.count >= 3 else {
                throw RenderCLIError.invalidConfiguration("pose camera requires position [lon, lat, altitudeMeters]")
            }
            poseCamera = ResolvedPoseCamera(
                position: coord3(positionValues),
                yawDegrees: options.bearing ?? doubleValue(configCamera?["yaw"]).map { Float($0) } ?? bearing,
                pitchDegrees: options.pitch ?? doubleValue(configCamera?["pitch"]).map { Float($0) } ?? 0,
                rollDegrees: doubleValue(configCamera?["roll"]).map { Float($0) } ?? 0,
                verticalFovDegrees: doubleValue(configCamera?["verticalFov"]).map { Float($0) } ?? 60)
        } else {
            poseCamera = nil
        }
        if let rawZoom = options.cameraZoom ?? doubleValue(configCamera?["cameraZoom"]) {
            cameraZoomAfterBounds = rawZoom
        } else if let styleZoom = options.zoomLevel ?? doubleValue(configCamera?["zoom"]) {
            cameraZoomAfterBounds = cameraZoom(styleZoom: styleZoom)
        } else {
            cameraZoomAfterBounds = nil
        }
        bearingAfterBounds =
            options.bearing != nil || configCamera?["bearing"] != nil
            ? bearing
            : nil
        warmupPitch = options.warmupPitch ?? doubleValue(configCamera?["warmupPitch"]).map { Float($0) }

        // Bounds (2d)
        let boundsValues = options.bounds ?? doubleList(config["bounds"])
        if let boundsValues, boundsValues.count == 4 {
            bounds = MCRectCoord(
                topLeft: MCCoord(systemIdentifier: epsg4326, x: boundsValues[0], y: boundsValues[3], z: 0),
                bottomRight: MCCoord(systemIdentifier: epsg4326, x: boundsValues[2], y: boundsValues[1], z: 0))
        } else {
            bounds = nil
        }
        boundsPaddingPc = options.boundsPaddingPc ?? doubleValue(config["boundsPaddingPc"]).map { Float($0) } ?? 0

        if let clearColorValues = options.clearColor ?? doubleList(config["clearColor"]), clearColorValues.count == 4 {
            clearColor = MTLClearColorMake(clearColorValues[0], clearColorValues[1], clearColorValues[2], clearColorValues[3])
        } else {
            clearColor = MTLClearColorMake(0.9, 0.95, 1.0, 1.0)
        }
        outputMode = try options.outputMode ?? parseOutputMode(config["outputMode"]) ?? .color
        samplingMetric = options.samplingMetric ?? .rasterTexels
        if outputMode == .sampling, samplingMetric == .meshVertices, !SamplingVisualizationSettings.supportsMeshDensity {
            // The shader would encode raster densities instead, indistinguishable in the output.
            throw RenderCLIError.invalidConfiguration("--sampling-metric mesh requires barycentric coordinate support")
        }
        samplingTileBorders = options.samplingTileBorders
        samplingMeshLines = options.samplingMeshLines
        samplingStrongestDirection = options.samplingStrongestDirection
        samplingTileIdentifiers = options.samplingTileIdentifiers
        if outputMode == .sampling, !layers.contains(where: \.supportsSamplingVisualization) {
            throw RenderCLIError.invalidConfiguration("outputMode sampling requires a raster or elevated-raster layer, or a map style with a raster source")
        }
        readinessMode =
            options.renderAtTimeout
            ? .renderAtTimeout
            : options.ignoreFailedTiles || (config["ignoreFailedTiles"] as? Bool) == true
                ? .ignoreFailedTiles
                : .strict

        // Video
        let videoJson = config["video"] as? [String: Any]
        isVideo = options.isVideo || (options.outputURL?.pathExtension.lowercased() == "mov")
        if isVideo, outputMode.isDepthVisualization {
            throw RenderCLIError.invalidConfiguration("depth output modes are only supported for still image renders")
        }
        if isVideo, options.renderAtTimeout {
            throw RenderCLIError.invalidConfiguration("--render-at-timeout is only supported for still image renders")
        }
        if isVideo, options.printTileStatistics {
            throw RenderCLIError.invalidConfiguration("--tile-statistics is only supported for still image renders")
        }
        videoDuration = options.duration ?? doubleValue(videoJson?["duration"]) ?? 15.0
        videoFrameRate = options.frameRate ?? doubleValue(videoJson?["framerate"]) ?? 60.0

        var keyframes: [MapVideoCameraKeyframe] = []
        if let keyframesJson = videoJson?["keyframes"] as? [[String: Any]] {
            for keyframeJson in keyframesJson {
                guard let time = doubleValue(keyframeJson["time"]),
                    let keyframeCenter = doubleList(keyframeJson["center"]),
                    keyframeCenter.count >= 2
                else {
                    throw RenderCLIError.invalidJSON("video keyframes require time and center [lon, lat, optional altitudeMeters]")
                }
                let keyframeZoom: Double
                if let rawZoom = doubleValue(keyframeJson["cameraZoom"]) {
                    keyframeZoom = rawZoom
                } else if let styleZoom = doubleValue(keyframeJson["zoom"]) {
                    keyframeZoom = cameraZoom(styleZoom: styleZoom)
                } else if let zoom {
                    keyframeZoom = zoom
                } else {
                    throw RenderCLIError.invalidJSON("video keyframes require zoom or cameraZoom")
                }
                keyframes.append(
                    MapVideoCameraKeyframe(
                        time: time,
                        center: coord(keyframeCenter),
                        zoom: keyframeZoom,
                        rotationDegrees: doubleValue(keyframeJson["bearing"]).map { Float($0) } ?? bearing,
                        pitchDegrees: doubleValue(keyframeJson["pitch"]).map { Float($0) } ?? pitch,
                        verticalDisplacement: doubleValue(keyframeJson["verticalDisplacement"]).map { Float($0) } ?? verticalDisplacement))
            }
        } else if isVideo, let camera {
            // Static camera video
            keyframes = [
                MapVideoCameraKeyframe(
                    time: 0,
                    center: camera.center,
                    zoom: camera.zoom,
                    rotationDegrees: camera.bearingDegrees,
                    pitchDegrees: camera.pitchDegrees,
                    verticalDisplacement: camera.verticalDisplacement)
            ]
        }
        videoKeyframes = keyframes

        globalState = try stateProperties(config["globalState"])
        var parsedFeatureState: [(identifier: String, properties: [String: MCVectorLayerFeatureInfoValue])] = []
        if let entries = config["featureState"] as? [[String: Any]] {
            for entry in entries {
                guard let identifier = entry["identifier"] as? String else {
                    throw RenderCLIError.invalidJSON("featureState entries require a string identifier")
                }
                parsedFeatureState.append(
                    (identifier: identifier, properties: try stateProperties(entry["properties"])))
            }
        }
        featureState = parsedFeatureState
    }
}

// MARK: - Input resolution

extension OmmRenderCLI {
    /// Resolves the ordered `--style`/`--layer` arguments into layer
    /// descriptions, and returns the parsed root object of the first style
    /// for the standard-property camera fallback.
    fileprivate static func resolveInputs(
        _ options: RenderOptions
    ) async throws -> (layers: [LayerDescription], firstStyleRoot: [String: Any]?) {
        var layers: [LayerDescription] = []
        var firstStyleRoot: [String: Any]?

        for (index, input) in options.layerInputs.enumerated() {
            switch input {
                case let .style(argument):
                    let jsonInput = try JSONInput(argument: argument, option: "--style")
                    let name = "style-\(index)"
                    // Parse the style JSON for the camera fallback (and, for
                    // local inputs, as the layer's style content).
                    let content = try await jsonInput.loadContent(fixturesURL: options.fixturesURL)
                    guard let data = content.data(using: .utf8),
                        let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any]
                    else {
                        throw RenderCLIError.invalidJSON("style is not a JSON object")
                    }
                    if firstStyleRoot == nil {
                        firstStyleRoot = root
                    }
                    let source: VectorStyleSource
                    switch jsonInput {
                        case let .url(url): source = .url(url.absoluteString)
                        case .inline, .file: source = .local(content)
                    }
                    layers.append(
                        .vector(
                            name: name, source: source, declaresTerrain: LayerDescription.hasTerrain(root),
                            drawsRaster: LayerDescription.hasRasterSource(root)))
                case let .layer(argument):
                    let jsonInput = try JSONInput(argument: argument, option: "--layer")
                    let json = try await jsonInput.loadObject(fixturesURL: options.fixturesURL)
                    layers.append(try LayerDescription.from(layerJson: json, index: index))
            }
        }

        if layers.contains(where: {
            if case .elevatedRaster = $0 { return true }
            return false
        }) {
            for index in layers.indices {
                if case let .vector(name, .url(styleUrl), _, _) = layers[index] {
                    let styleInput = try JSONInput(argument: styleUrl, option: "styleUrl")
                    let style = try await styleInput.loadObject(fixturesURL: options.fixturesURL)
                    layers[index] = .vector(
                        name: name, source: .url(styleUrl),
                        declaresTerrain: LayerDescription.hasTerrain(style), drawsRaster: LayerDescription.hasRasterSource(style))
                }
            }
        }

        return (layers, firstStyleRoot)
    }

    fileprivate static func loadConfig(_ options: RenderOptions) async throws -> [String: Any] {
        guard let configArgument = options.configArgument else {
            return [:]
        }
        let jsonInput = try JSONInput(argument: configArgument, option: "--config")
        return try await jsonInput.loadObject(fixturesURL: options.fixturesURL)
    }
}

// MARK: - Options

private enum LayerInputArgument {
    case style(String)
    case layer(String)
}

private struct RenderOptions {
    let layerInputs: [LayerInputArgument]
    let configArgument: String?
    let fixturesURL: URL?
    let offlineDirectory: URL?
    let offlineRegion: String?
    let outputURL: URL?
    let width: Int?
    let height: Int?
    let timeout: TimeInterval?
    let is3d: Bool?
    let isVideo: Bool
    let center: [Double]?
    let zoomLevel: Double?
    let cameraZoom: Double?
    let bearing: Float?
    let pitch: Float?
    let warmupPitch: Float?
    let verticalDisplacement: Float?
    let bounds: [Double]?
    let boundsPaddingPc: Float?
    let clearColor: [Double]?
    let outputMode: RenderOutputMode?
    let samplingMetric: SamplingVisualizationSettings.Metric?
    let samplingTileBorders: Bool
    let samplingMeshLines: Bool
    let samplingStrongestDirection: Bool
    let samplingTileIdentifiers: Bool
    let renderAtTimeout: Bool
    let printTileStatistics: Bool
    let ignoreFailedTiles: Bool
    let tileScaleFactor: Double?
    let duration: TimeInterval?
    let frameRate: Double?
    let videoStartTime: TimeInterval?
    let videoFrameCount: Int?

    init(arguments: [String]) throws {
        var layerInputs: [LayerInputArgument] = []
        var configArgument: String?
        var fixturesURL: URL?
        var offlineDirectory: URL?
        var offlineRegion: String?
        var outputURL: URL?
        var width: Int?
        var height: Int?
        var timeout: TimeInterval?
        var is3d: Bool?
        var isVideo = false
        var center: [Double]?
        var zoomLevel: Double?
        var cameraZoom: Double?
        var bearing: Float?
        var pitch: Float?
        var warmupPitch: Float?
        var verticalDisplacement: Float?
        var bounds: [Double]?
        var boundsPaddingPc: Float?
        var clearColor: [Double]?
        var outputMode: RenderOutputMode?
        var samplingMetric: SamplingVisualizationSettings.Metric?
        var samplingTileBorders = false
        var samplingMeshLines = false
        var samplingStrongestDirection = false
        var samplingTileIdentifiers = false
        var renderAtTimeout = false
        var printTileStatistics = false
        var ignoreFailedTiles = false
        var tileScaleFactor: Double?
        var duration: TimeInterval?
        var frameRate: Double?
        var videoStartTime: TimeInterval?
        var videoFrameCount: Int?

        var index = 1
        while index < arguments.count {
            let argument = arguments[index]
            switch argument {
                case "--style":
                    index += 1
                    layerInputs.append(.style(try Self.value(at: index, in: arguments, for: argument)))
                case "--layer":
                    index += 1
                    layerInputs.append(.layer(try Self.value(at: index, in: arguments, for: argument)))
                case "--config":
                    index += 1
                    configArgument = try Self.value(at: index, in: arguments, for: argument)
                case "--offline-directory":
                    index += 1
                    offlineDirectory = URL(fileURLWithPath: try Self.value(at: index, in: arguments, for: argument), isDirectory: true)
                case "--offline-region":
                    index += 1
                    offlineRegion = try Self.value(at: index, in: arguments, for: argument)
                case "--fixtures":
                    index += 1
                    let path = try Self.value(at: index, in: arguments, for: argument)
                    let url = URL(fileURLWithPath: path, isDirectory: true).standardizedFileURL
                    var isDirectory: ObjCBool = false
                    guard FileManager.default.fileExists(atPath: url.path, isDirectory: &isDirectory),
                        isDirectory.boolValue
                    else {
                        throw RenderCLIError.invalidValue(argument)
                    }
                    fixturesURL = url
                case "--output":
                    index += 1
                    outputURL = URL(fileURLWithPath: try Self.value(at: index, in: arguments, for: argument))
                case "--width":
                    index += 1
                    width = try Self.intValue(at: index, in: arguments, for: argument)
                case "--height":
                    index += 1
                    height = try Self.intValue(at: index, in: arguments, for: argument)
                case "--timeout":
                    index += 1
                    timeout = try Self.timeValue(at: index, in: arguments, for: argument)
                case "--is3d":
                    is3d = true
                case "--is2d":
                    is3d = false
                case "--video":
                    isVideo = true
                case "--center":
                    index += 1
                    center = try Self.doubleList(at: index, in: arguments, for: argument, count: 2)
                case "--zoom":
                    index += 1
                    zoomLevel = try Self.doubleValue(at: index, in: arguments, for: argument)
                case "--camera-zoom":
                    index += 1
                    cameraZoom = try Self.doubleValue(at: index, in: arguments, for: argument)
                case "--bearing":
                    index += 1
                    bearing = try Self.floatValue(at: index, in: arguments, for: argument)
                case "--pitch":
                    index += 1
                    pitch = try Self.floatValue(at: index, in: arguments, for: argument)
                case "--warmup-pitch":
                    index += 1
                    warmupPitch = try Self.floatValue(at: index, in: arguments, for: argument)
                case "--vertical-displacement":
                    index += 1
                    verticalDisplacement = try Self.floatValue(at: index, in: arguments, for: argument)
                case "--bounds":
                    index += 1
                    bounds = try Self.doubleList(at: index, in: arguments, for: argument, count: 4)
                case "--padding":
                    index += 1
                    boundsPaddingPc = try Self.floatValue(at: index, in: arguments, for: argument)
                case "--clear-color":
                    index += 1
                    clearColor = try Self.colorValue(at: index, in: arguments, for: argument)
                case "--output-mode":
                    index += 1
                    outputMode = try Self.outputModeValue(at: index, in: arguments, for: argument)
                case "--sampling-metric":
                    index += 1
                    switch try Self.value(at: index, in: arguments, for: argument) {
                        case "raster": samplingMetric = .rasterTexels
                        case "dem": samplingMetric = .demTexels
                        case "mesh": samplingMetric = .meshVertices
                        default: throw RenderCLIError.invalidValue(argument)
                    }
                case "--sampling-tile-borders":
                    samplingTileBorders = true
                case "--sampling-mesh-lines":
                    samplingMeshLines = true
                case "--sampling-strongest-direction":
                    samplingStrongestDirection = true
                case "--sampling-tile-identifiers":
                    samplingTileIdentifiers = true
                case "--render-at-timeout":
                    renderAtTimeout = true
                case "--tile-statistics":
                    printTileStatistics = true
                case "--ignore-failed-tiles":
                    ignoreFailedTiles = true
                case "--tile-scale-factor":
                    index += 1
                    tileScaleFactor = try Self.doubleValue(at: index, in: arguments, for: argument)
                case "--duration":
                    index += 1
                    duration = try Self.timeValue(at: index, in: arguments, for: argument)
                case "--framerate":
                    index += 1
                    frameRate = try Self.doubleValue(at: index, in: arguments, for: argument)
                case "--video-start-time":
                    index += 1
                    videoStartTime = try Self.nonNegativeTimeValue(at: index, in: arguments, for: argument)
                case "--video-frame-count":
                    index += 1
                    videoFrameCount = try Self.intValue(at: index, in: arguments, for: argument)
                case "--help", "-h":
                    throw RenderCLIError.help
                default:
                    throw RenderCLIError.unknownArgument(argument)
            }
            index += 1
        }

        guard !layerInputs.isEmpty else {
            throw RenderCLIError.missingValue("--style or --layer")
        }

        self.layerInputs = layerInputs
        self.configArgument = configArgument
        guard (offlineDirectory == nil) == (offlineRegion == nil), offlineDirectory == nil || fixturesURL == nil else {
            throw RenderCLIError.invalidConfiguration("Use --offline-directory and --offline-region together, without --fixtures")
        }
        self.offlineDirectory = offlineDirectory
        self.offlineRegion = offlineRegion
        self.fixturesURL = fixturesURL
        self.outputURL = outputURL
        self.width = width
        self.height = height
        self.timeout = timeout
        self.is3d = is3d
        self.isVideo = isVideo
        self.center = center
        self.zoomLevel = zoomLevel
        self.cameraZoom = cameraZoom
        self.bearing = bearing
        self.pitch = pitch
        self.warmupPitch = warmupPitch
        self.verticalDisplacement = verticalDisplacement
        self.bounds = bounds
        self.boundsPaddingPc = boundsPaddingPc
        self.clearColor = clearColor
        self.outputMode = outputMode
        self.samplingMetric = samplingMetric
        self.samplingTileBorders = samplingTileBorders
        self.samplingMeshLines = samplingMeshLines
        self.samplingStrongestDirection = samplingStrongestDirection
        self.samplingTileIdentifiers = samplingTileIdentifiers
        self.renderAtTimeout = renderAtTimeout
        self.printTileStatistics = printTileStatistics
        self.ignoreFailedTiles = ignoreFailedTiles
        self.tileScaleFactor = tileScaleFactor
        self.duration = duration
        self.frameRate = frameRate
        self.videoStartTime = videoStartTime
        self.videoFrameCount = videoFrameCount
    }

    private static func value(at index: Int, in arguments: [String], for option: String) throws -> String {
        guard index < arguments.count else {
            throw RenderCLIError.missingValue(option)
        }
        return arguments[index]
    }

    private static func intValue(at index: Int, in arguments: [String], for option: String) throws -> Int {
        guard let value = Int(try value(at: index, in: arguments, for: option)), value > 0 else {
            throw RenderCLIError.invalidValue(option)
        }
        return value
    }

    private static func timeValue(at index: Int, in arguments: [String], for option: String) throws -> TimeInterval {
        guard let value = TimeInterval(try value(at: index, in: arguments, for: option)), value > 0 else {
            throw RenderCLIError.invalidValue(option)
        }
        return value
    }

    private static func nonNegativeTimeValue(at index: Int, in arguments: [String], for option: String) throws -> TimeInterval {
        guard let value = TimeInterval(try value(at: index, in: arguments, for: option)), value >= 0 else {
            throw RenderCLIError.invalidValue(option)
        }
        return value
    }

    private static func floatValue(at index: Int, in arguments: [String], for option: String) throws -> Float {
        guard let value = Float(try value(at: index, in: arguments, for: option)) else {
            throw RenderCLIError.invalidValue(option)
        }
        return value
    }

    private static func doubleValue(at index: Int, in arguments: [String], for option: String) throws -> Double {
        guard let value = Double(try value(at: index, in: arguments, for: option)) else {
            throw RenderCLIError.invalidValue(option)
        }
        return value
    }

    private static func doubleList(at index: Int, in arguments: [String], for option: String, count: Int) throws -> [Double] {
        let values = try value(at: index, in: arguments, for: option)
            .split(separator: ",")
            .map { Double($0.trimmingCharacters(in: .whitespaces)) }
        guard values.count == count, !values.contains(nil) else {
            throw RenderCLIError.invalidValue(option)
        }
        return values.compactMap { $0 }
    }

    /// Parses "r,g,b" or "r,g,b,a" (alpha defaults to 1.0).
    private static func colorValue(at index: Int, in arguments: [String], for option: String) throws -> [Double] {
        let values = try value(at: index, in: arguments, for: option)
            .split(separator: ",")
            .map { Double($0.trimmingCharacters(in: .whitespaces)) }
        guard values.count == 3 || values.count == 4, !values.contains(nil) else {
            throw RenderCLIError.invalidValue(option)
        }
        var components = values.compactMap { $0 }
        if components.count == 3 {
            components.append(1.0)
        }
        return components
    }

    private static func outputModeValue(at index: Int, in arguments: [String], for option: String) throws -> RenderOutputMode {
        let rawValue = try value(at: index, in: arguments, for: option)
        guard let mode = RenderOutputMode(rawValue: rawValue) else {
            throw RenderCLIError.invalidValue(option)
        }
        return mode
    }
}

private enum RenderCLIError: Error, CustomStringConvertible {
    case help
    case unknownArgument(String)
    case missingValue(String)
    case invalidValue(String)
    case invalidJSON(String)
    case invalidConfiguration(String)
    case layerCreationFailed(String)
    case imageConversionFailed
    case imageWriteFailed(URL)

    var description: String {
        switch self {
            case .help:
                return """
                    Usage: omm-render (--style <input> | --layer <input>)... [--config <input>] [options]

                    --offline-directory <path>   Installed offline region cache
                    --offline-region <z/x/y>     Region identifier in that cache

                    Each <input> is inline JSON (starts with {), an http(s) URL, or a
                    file path. With --fixtures, fixture:// and local:// URLs are also
                    accepted. Layers are drawn in the order given.

                    --style <input>   shortcut for a vector layer; the input is a MapLibre
                                      style JSON (URL, file or inline). Its standard root
                                      properties (center, zoom, bearing, pitch) serve as the
                                      lowest-priority camera fallback.
                    --layer <input>   a layer JSON object:
                                      { "type": "vector", "styleUrl": <url> | "style": {...} }
                                      { "type": "raster", "url": <tile-url-template>,
                                        "minZoom": 0, "maxZoom": 20 }
                                      { "type": "elevated-raster", "url": <tile-url-template>,
                                        "maxZoom": 20, "elevationUrl": <tile-url-template>,
                                        "elevationMaxZoom": 17, "subdivisionFactor": 5,
                                        "terrainPresentation": "raster-only|outline-only|mix",
                                        "terrainRasterMix": 0.5 }
                                      { "type": "solar-path", "timeZone": "Europe/Zurich",
                                        "dateTime": "2026-06-21T11:30:00+02:00" }
                                      { "type": "mountain-shadow", "url": <horizon-tile-url-template>,
                                        "maxZoom": 12, "azimuths": 36, "time": "2026-09-27T15:30:00Z" }
                                      solar-path and mountain-shadow require is3d=true; mountain-shadow
                                      follows the elevated-raster layer it lies on.
                                      Native lines use type line; GeoJSON annotations use a vector layer with
                                      an inline geojson source and symbol/line/fill style layers.
                    --config <input>  render configuration JSON:
                                      { "width": 1024, "height": 768,
                                        "is3d": true,
                                        "camera": { "center": [lon, lat, optionalAltitudeMeters], "zoom": 11.5,
                                          "cameraZoom": 320000, "bearing": -20, "pitch": 76,
                                          "verticalDisplacement": -0.05, "warmupPitch": 45 },
                                        "camera": { "mode": "pose",
                                          "position": [lon, lat, altitudeMeters],
                                          "yaw": -20, "pitch": -25, "roll": 0,
                                          "verticalFov": 60 },
                                        "bounds": [minLon, minLat, maxLon, maxLat],
                                        "boundsPaddingPc": 0.05,
                                        "clearColor": [0.86, 0.97, 1.0, 1.0],
                                        "outputMode": "color",
                                        "ignoreFailedTiles": false,
                                        "tileScaleFactor": 2,
                                        "video": { "duration": 10, "framerate": 30,
                                          "keyframes": [ { "time": 0, "center": [lon, lat, optionalAltitudeMeters],
                                            "cameraZoom": 210000, "bearing": -20,
                                            "pitch": 77, "verticalDisplacement": -0.05 } ] } }

                    Options (override the config):
                      --fixtures <dir>            disable network resource loading and load
                                                  fonts from <dir>/fonts and map resources
                                                  from the fixture directory
                      --output <path>              output file (.png, or .mov for videos)
                      --width/--height <px>        output size (default 1024x768)
                      --timeout <s>                readiness timeout (default 30)
                      --is3d / --is2d              force globe or planar rendering
                      --center <lon,lat>           camera center
                      --zoom <level>               style zoom level (e.g. 11.5)
                      --camera-zoom <value>        raw camera zoom (overrides --zoom)
                      --bearing/--pitch <deg>      camera angles
                      --vertical-displacement <v>  3d orbit camera offset
                      --warmup-pitch <deg>         extra tile-prefetch pass at this pitch
                      --bounds <a,b,c,d>           2d bounds minLon,minLat,maxLon,maxLat
                      --padding <pc>               bounds padding (0..1)
                      --clear-color <r,g,b[,a]>    background color, components 0..1
                      --output-mode <color|sampling|depth|depthLog|depthContours>
                                                  output color, raster sampling, raw depth,
                                                  logarithmic depth, or depth contour diagnostics
                      --sampling-metric <raster|dem|mesh>
                                                  sampling density of raster texels, terrain
                                                  height-field texels, or mesh vertices per pixel
                      --sampling-tile-borders       darken tile edges in sampling output (not decodable)
                      --sampling-mesh-lines         darken mesh triangle edges in sampling output (not decodable)
                      --sampling-strongest-direction
                                                  encode the most detailed instead of the least
                                                  detailed texel direction
                      --sampling-tile-identifiers  write each raster tile's identifier as RGB
                      --render-at-timeout           render what has loaded when the timeout expires
                                                  (still images only)
                      --tile-statistics             print the tiles each source needs for the view
                                                  (still images only)
                      --ignore-failed-tiles         render diagnostic images even if tile loading
                                                  leaves a layer in ERROR
                      --tile-scale-factor <f>      raise tile LOD, e.g. 2 for 2x-resolution output
                      --video                      render a video (or use a .mov output)
                      --duration <s> --framerate <fps>
                      --video-start-time <s> --video-frame-count <n>
                    """
            case let .unknownArgument(argument):
                return "Unknown argument: \(argument)"
            case let .missingValue(option):
                return "Missing value for \(option)"
            case let .invalidValue(option):
                return "Invalid value for \(option)"
            case let .invalidJSON(reason):
                return "Invalid JSON input: \(reason)"
            case let .invalidConfiguration(reason):
                return "Invalid configuration: \(reason)"
            case let .layerCreationFailed(name):
                return "Could not create layer: \(name)"
            case .imageConversionFailed:
                return "Could not convert rendered image to CGImage"
            case let .imageWriteFailed(url):
                return "Could not write PNG to \(url.path)"
        }
    }
}

private func defaultOutputURL(isVideo: Bool) -> URL {
    let formatter = ISO8601DateFormatter()
    formatter.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
    let stamp = formatter.string(from: Date())
        .replacingOccurrences(of: ":", with: "-")
        .replacingOccurrences(of: ".", with: "-")
    let fileExtension = isVideo ? "mov" : "png"
    return URL(fileURLWithPath: "/tmp/openmobilemaps-maprenderer-\(stamp).\(fileExtension)")
}

private final class MovieFrameWriter: @unchecked Sendable {
    private let writer: AVAssetWriter
    private let input: AVAssetWriterInput
    private let adaptor: AVAssetWriterInputPixelBufferAdaptor
    private let width: Int
    private let height: Int
    private let frameCount: Int
    private let progress: ((Int, Int) -> Void)?
    private static let presentationTimeScale: CMTimeScale = 1_000_000

    init(
        url: URL,
        size: CGSize,
        frameCount: Int,
        progress: ((Int, Int) -> Void)? = nil
    ) throws {
        if FileManager.default.fileExists(atPath: url.path) {
            try FileManager.default.removeItem(at: url)
        }

        width = Int(size.width.rounded())
        height = Int(size.height.rounded())
        self.frameCount = frameCount
        self.progress = progress
        writer = try AVAssetWriter(outputURL: url, fileType: .mov)
        input = AVAssetWriterInput(
            mediaType: .video,
            outputSettings: [
                AVVideoCodecKey: AVVideoCodecType.h264,
                AVVideoWidthKey: width,
                AVVideoHeightKey: height,
            ])
        input.expectsMediaDataInRealTime = false

        adaptor = AVAssetWriterInputPixelBufferAdaptor(
            assetWriterInput: input,
            sourcePixelBufferAttributes: [
                kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
                kCVPixelBufferWidthKey as String: width,
                kCVPixelBufferHeightKey as String: height,
            ])

        guard writer.canAdd(input) else {
            throw RenderCLIError.imageWriteFailed(url)
        }
        writer.add(input)

        guard writer.startWriting() else {
            throw RenderCLIError.imageWriteFailed(url)
        }
        writer.startSession(atSourceTime: .zero)
    }

    func append(_ frame: MapVideoRenderFrame) throws {
        try autoreleasepool {
            let waitStart = Date()
            while !input.isReadyForMoreMediaData {
                Thread.sleep(forTimeInterval: 0.005)
            }
            let waitMs = Self.elapsedMilliseconds(since: waitStart)
            let presentationTime = CMTime(seconds: frame.time, preferredTimescale: Self.presentationTimeScale)
            let conversionStart = Date()
            guard let pixelBuffer = makePixelBuffer(from: frame.image, width: width, height: height) else {
                throw RenderCLIError.imageConversionFailed
            }
            let conversionMs = Self.elapsedMilliseconds(since: conversionStart)
            let appendStart = Date()
            guard adaptor.append(pixelBuffer, withPresentationTime: presentationTime) else {
                throw RenderCLIError.imageWriteFailed(writer.outputURL)
            }
            let appendMs = Self.elapsedMilliseconds(since: appendStart)
            if Self.isProfilingEnabled {
                print("[VideoProfile] frame \(frame.frameIndex + 1)/\(frameCount) writer_wait_ms=\(waitMs) pixel_buffer_ms=\(conversionMs) writer_append_ms=\(appendMs)")
                fflush(stdout)
            }
            progress?(frame.frameIndex, frameCount)
        }
    }

    func finish() throws {
        input.markAsFinished()
        let semaphore = DispatchSemaphore(value: 0)
        writer.finishWriting {
            semaphore.signal()
        }
        semaphore.wait()

        guard writer.status == .completed else {
            throw RenderCLIError.imageWriteFailed(writer.outputURL)
        }
    }

    func cancel() {
        writer.cancelWriting()
    }

    private static var isProfilingEnabled: Bool {
        ProcessInfo.processInfo.environment["OMM_MAP_VIDEO_PROFILE"] == "1"
    }

    private static func elapsedMilliseconds(since start: Date) -> String {
        String(format: "%.1f", Date().timeIntervalSince(start) * 1_000.0)
    }
}

private func writeMovie(
    _ frames: [MapVideoRenderFrame],
    to url: URL,
    size: CGSize,
    progress: ((Int, Int) -> Void)? = nil
) throws {
    guard !frames.isEmpty else {
        throw RenderCLIError.imageWriteFailed(url)
    }

    let movieWriter = try MovieFrameWriter(
        url: url,
        size: size,
        frameCount: frames.count,
        progress: progress)
    do {
        for frame in frames {
            try movieWriter.append(frame)
        }
        try movieWriter.finish()
    } catch {
        movieWriter.cancel()
        throw error
    }
}

private func makePixelBuffer(from image: NSImage, width: Int, height: Int) -> CVPixelBuffer? {
    var pixelBuffer: CVPixelBuffer?
    let status = CVPixelBufferCreate(
        kCFAllocatorDefault,
        width,
        height,
        kCVPixelFormatType_32BGRA,
        [
            kCVPixelBufferCGImageCompatibilityKey as String: true,
            kCVPixelBufferCGBitmapContextCompatibilityKey as String: true,
        ] as CFDictionary,
        &pixelBuffer)
    guard status == kCVReturnSuccess, let pixelBuffer else {
        return nil
    }

    var rect = CGRect(origin: .zero, size: image.size)
    guard let cgImage = image.cgImage(forProposedRect: &rect, context: nil, hints: nil) else {
        return nil
    }

    CVPixelBufferLockBaseAddress(pixelBuffer, [])
    defer { CVPixelBufferUnlockBaseAddress(pixelBuffer, []) }

    guard
        let context = CGContext(
            data: CVPixelBufferGetBaseAddress(pixelBuffer),
            width: width,
            height: height,
            bitsPerComponent: 8,
            bytesPerRow: CVPixelBufferGetBytesPerRow(pixelBuffer),
            space: CGColorSpaceCreateDeviceRGB(),
            bitmapInfo: CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)
    else {
        return nil
    }

    context.clear(CGRect(x: 0, y: 0, width: width, height: height))
    context.draw(cgImage, in: CGRect(x: 0, y: 0, width: width, height: height))
    return pixelBuffer
}

private func writePNG(_ image: NSImage, to url: URL) throws {
    var rect = CGRect(origin: .zero, size: image.size)
    guard let cgImage = image.cgImage(forProposedRect: &rect, context: nil, hints: nil) else {
        throw RenderCLIError.imageConversionFailed
    }

    guard
        let destination = CGImageDestinationCreateWithURL(
            url as CFURL,
            kUTTypePNG,
            1,
            nil)
    else {
        throw RenderCLIError.imageWriteFailed(url)
    }

    CGImageDestinationAddImage(destination, cgImage, nil)
    guard CGImageDestinationFinalize(destination) else {
        throw RenderCLIError.imageWriteFailed(url)
    }
}

await OmmRenderCLI.main()
