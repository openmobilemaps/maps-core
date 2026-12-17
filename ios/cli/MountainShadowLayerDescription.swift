import Foundation
import MapCore
import MapCoreSharedModule
import MapsXR
import MapsXRSharedModule

/// The terrain a `mountain-shadow` layer lies on: the configs and tile settings of the preceding
/// `elevated-raster` layer. Horizon tiles select independently and follow the map's height field.
struct MountainShadowTerrain {
    let subdivisionFactor: Int32
    let useMaskTileGeometry: Bool
}

/// Parsed `mountain-shadow` CLI layer: MapsXR mountain shadows from horizon tiles over the preceding
/// `elevated-raster` layer, see maps-xr/docs/mountain-shadow.md.
struct MountainShadowLayerDescription {
    private struct Failure: Error, CustomStringConvertible {
        let description: String
    }

    let name: String
    let url: String
    let minZoom: Int32
    let maxZoom: Int32
    let azimuths: Int32
    let shadowStrength: Float
    let skyOcclusion: Float
    let timestampMillis: Int64?

    init(json: [String: Any], name: String) throws {
        func number(_ key: String) -> Double? { (json[key] as? NSNumber)?.doubleValue }
        func strength(_ key: String, default defaultValue: Float) throws -> Float {
            let value = number(key).map(Float.init) ?? defaultValue
            guard value.isFinite, (0...1).contains(value) else {
                throw Failure(description: "mountain-shadow \(key) must be between 0 and 1")
            }
            return value
        }
        guard let url = json["url"] as? String else {
            throw Failure(description: "mountain-shadow layer requires url")
        }
        self.name = name
        self.url = url
        minZoom = Int32(number("minZoom") ?? 0)
        maxZoom = Int32(number("maxZoom") ?? 12)
        guard (0...20).contains(minZoom), (minZoom...20).contains(maxZoom) else {
            throw Failure(description: "mountain-shadow minZoom and maxZoom must satisfy 0 <= minZoom <= maxZoom <= 20")
        }
        let azimuths = Int32(number("azimuths") ?? 36)
        self.azimuths = azimuths
        guard (2...10).contains(where: { $0 * $0 == azimuths }) else {
            throw Failure(description: "mountain-shadow azimuths must be a square of 2 to 10 pages per side")
        }
        shadowStrength = try strength("shadowStrength", default: 0.6)
        skyOcclusion = try strength("skyOcclusion", default: 0.5)
        if let time = json["time"] {
            guard let text = time as? String, let date = Self.parseDate(text) else {
                throw Failure(description: "mountain-shadow time must be an ISO-8601 instant, e.g. 2026-09-27T15:30:00Z")
            }
            timestampMillis = Int64((date.timeIntervalSince1970 * 1000).rounded())
        } else {
            timestampMillis = nil
        }
    }

    func makeLayer(terrain: MountainShadowTerrain, loaders: [MCLoaderInterface]) throws -> MCTiled2dMapRasterLayerInterface {
        guard
            let horizonConfig = MCDefaultTiled2dMapLayerConfigs.webMercatorCustom(
                name, urlFormat: url,
                zoomInfo: MCTiled2dMapZoomInfo(
                    zoomLevelScaleFactor: 1, numDrawPreviousLayers: 0, numDrawPreviousOrLaterTLayers: 0,
                    adaptScaleToScreen: true, maskTile: terrain.useMaskTileGeometry, underzoom: true, overzoom: true),
                minZoomLevel: minZoom, maxZoomLevel: maxZoom),
            let layer = XRMountainShadowRenderingInterface.create(azimuths, factory: MountainShadowMetalFactory()),
            let raster = MCTiled2dMapRasterLayerInterface.create(
                horizonConfig, loaders: loaders)
        else {
            throw Failure(description: "cannot create mountain-shadow layer \(name)")
        }
        raster.setRendering(layer.asRasterRenderingInterface())
        layer.setShadowStrength(shadowStrength)
        layer.setSkyOcclusion(skyOcclusion)
        layer.setTime(timestampMillis.map { NSNumber(value: $0) })
        raster.setUseMaskTileGeometry(terrain.useMaskTileGeometry)
        raster.set3dSubdivisionFactor(terrain.subdivisionFactor)
        return raster
    }

    func makeCombinedLayer(imageryConfig: MCTiled2dMapLayerConfig, loaders: [MCLoaderInterface]) throws -> MCTiled2dMapRasterLayerInterface {
        guard
            let horizon = MCDefaultTiled2dMapLayerConfigs.webMercatorCustom(
                name, urlFormat: url,
                zoomInfo: MCTiled2dMapZoomInfo(
                    zoomLevelScaleFactor: 1, numDrawPreviousLayers: 0, numDrawPreviousOrLaterTLayers: 0,
                    adaptScaleToScreen: true, maskTile: true, underzoom: true, overzoom: true),
                minZoomLevel: minZoom, maxZoomLevel: maxZoom),
            let layer = XRMountainShadowRasterLayerInterface.create(
                imageryConfig, shadowConfig: horizon, loaders: loaders, azimuths: azimuths,
                factory: MountainShadowRasterMetalFactory()),
            let raster = layer.asRasterLayerInterface()
        else { throw Failure(description: "cannot create combined mountain-shadow raster \(name)") }
        layer.setShadowStrength(shadowStrength)
        layer.setTime(timestampMillis.map { NSNumber(value: $0) })
        return raster
    }

    private static func parseDate(_ text: String) -> Date? {
        let formatter = ISO8601DateFormatter()
        if let date = formatter.date(from: text) {
            return date
        }
        formatter.formatOptions.insert(.withFractionalSeconds)
        return formatter.date(from: text)
    }
}
