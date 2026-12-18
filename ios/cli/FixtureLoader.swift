import Foundation
import MapCore

/// Loads map resources from a directory without falling back to the network.
final class FixtureLoader: NSObject, MCLoaderInterface, MCTiled2dMapVectorLayerLocalDataProviderInterface, @unchecked Sendable {
    private let rootURL: URL
    private let rootPathPrefix: String

    /// Creates a loader rooted at the supplied fixture directory.
    init(rootURL: URL) {
        self.rootURL = rootURL.standardizedFileURL.resolvingSymlinksInPath()
        rootPathPrefix = self.rootURL.path.hasSuffix("/") ? self.rootURL.path : self.rootURL.path + "/"
        super.init()
    }

    /// Loads an image resource synchronously from the fixture directory.
    func loadTexture(_ url: String, etag _: String?, generateMipmaps: Bool, premultiplyAlpha: Bool) -> MCTextureLoaderResult {
        guard let fileURL = resourceURL(for: url) else {
            reportMissing("texture", url)
            return missingTexture()
        }
        let result = loadTextureFile(fileURL, generateMipmaps: generateMipmaps, premultiplyAlpha: premultiplyAlpha)
        if result.status != .OK { reportMissing("texture", url) }
        return result
    }

    /// Loads a binary resource synchronously from the fixture directory.
    func loadData(_ url: String, etag _: String?) -> MCDataLoaderResult {
        guard let fileURL = resourceURL(for: url) else {
            reportMissing("data", url)
            return missingData()
        }
        let result = loadDataFile(fileURL)
        if result.status != .OK { reportMissing("data", url) }
        return result
    }

    /// Loads an image resource asynchronously from the fixture directory.
    func loadTextureAsync(_ url: String, etag: String?, generateMipmaps: Bool, premultiplyAlpha: Bool) -> DJFuture<MCTextureLoaderResult> {
        fulfilled(loadTexture(url, etag: etag, generateMipmaps: generateMipmaps, premultiplyAlpha: premultiplyAlpha))
    }

    /// Loads a binary resource asynchronously from the fixture directory.
    func loadDataAsync(_ url: String, etag: String?) -> DJFuture<MCDataLoaderResult> {
        fulfilled(loadData(url, etag: etag))
    }

    func hasCached(_: String) -> NSNumber? {
        nil
    }

    /// Does nothing because fixture reads complete synchronously.
    func cancel(_: String) {}

    /// Returns no style override; the CLI supplies style JSON directly.
    func getStyleJson() -> String? {
        nil
    }

    /// Loads `<root>/sprites/<spriteId>[@Nx].png`, then tries the sprite URL mapping.
    func loadSpriteAsync(_ spriteId: String, url: String, scale: Int32) -> DJFuture<MCTextureLoaderResult> {
        let result =
            spriteURL(spriteId: spriteId, url: url, scale: scale, ext: "png")
            .map { loadTextureFile($0, generateMipmaps: true, premultiplyAlpha: true) } ?? missingTexture(status: .ERROR_NETWORK)
        if result.status != .OK { reportMissing("sprite texture", "\(spriteId) scale=\(scale) url=\(url)") }
        return fulfilled(result)
    }

    /// Loads `<root>/sprites/<spriteId>[@Nx].json`, then tries the sprite URL mapping.
    func loadSpriteJsonAsync(_ spriteId: String, url: String, scale: Int32) -> DJFuture<MCDataLoaderResult> {
        let result =
            spriteURL(spriteId: spriteId, url: url, scale: scale, ext: "json")
            .map(loadDataFile) ?? missingData(status: .ERROR_NETWORK)
        if result.status != .OK { reportMissing("sprite JSON", "\(spriteId) scale=\(scale) url=\(url)") }
        return fulfilled(result)
    }

    /// Loads a source-named GeoJSON fixture, then tries the URL mapping.
    func loadGeojson(_ sourceName: String, url: String) -> DJFuture<MCDataLoaderResult> {
        let candidates = [
            containedURL(components: ["geojson", sourceName + ".geojson"]),
            containedURL(components: [sourceName + ".geojson"]),
            resourceURL(for: url),
        ]
        let result =
            candidates.compactMap { $0 }.first(where: fileExists)
            .map(loadDataFile) ?? missingData()
        if result.status != .OK { reportMissing("GeoJSON", "\(sourceName) url=\(url)") }
        return fulfilled(result)
    }

    private func spriteURL(spriteId: String, url: String, scale: Int32, ext: String) -> URL? {
        let suffix = scale > 1 ? "@\(scale)x" : ""
        let namedSprite = containedURL(components: ["sprites", spriteId + suffix + "." + ext])
        let baseSprite = containedURL(components: ["sprites", spriteId + "." + ext])
        let mappedSprite = resourceURL(for: url)
            .map {
                $0.deletingPathExtension()
                    .deletingLastPathComponent()
                    .appendingPathComponent($0.deletingPathExtension().lastPathComponent + suffix)
                    .appendingPathExtension(ext)
            }
        return [namedSprite, baseSprite, mappedSprite]
            .compactMap { $0 }
            .first(where: fileExists)
    }

    private func resourceURL(for rawURL: String) -> URL? {
        let trimmed = rawURL.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }

        if let url = URL(string: trimmed), let scheme = url.scheme?.lowercased() {
            switch scheme {
                case "file":
                    return containedFileURL(url)
                case "fixture", "local", "http", "https":
                    return containedURL(components: pathComponents(host: url.host, path: url.path))
                default:
                    return nil
            }
        }

        return containedURL(components: pathComponents(host: nil, path: trimmed))
    }

    private func pathComponents(host: String?, path: String) -> [String] {
        let parts = ([host].compactMap { $0 } + path.split(separator: "/").map(String.init))
            .compactMap { $0.removingPercentEncoding }
        guard !parts.contains(where: { $0 == ".." || $0.contains("/") || $0.contains("\\") }) else {
            return []
        }
        return parts.filter { !$0.isEmpty && $0 != "." }
    }

    private func containedURL(components: [String]) -> URL? {
        guard !components.isEmpty else { return nil }
        let candidate = components.reduce(rootURL) { $0.appendingPathComponent($1) }
            .standardizedFileURL
            .resolvingSymlinksInPath()
        return candidate.path.hasPrefix(rootPathPrefix) ? candidate : nil
    }

    private func containedFileURL(_ url: URL) -> URL? {
        let candidate = url.standardizedFileURL.resolvingSymlinksInPath()
        return candidate.path.hasPrefix(rootPathPrefix) ? candidate : nil
    }

    private func fileExists(_ url: URL) -> Bool {
        FileManager.default.fileExists(atPath: url.path)
    }

    private func loadTextureFile(_ url: URL, generateMipmaps: Bool, premultiplyAlpha: Bool) -> MCTextureLoaderResult {
        do {
            return .init(
                data: try TextureHolder(Data(contentsOf: url, options: .mappedIfSafe), generateMipmaps: generateMipmaps, premultiplyAlpha: premultiplyAlpha),
                etag: nil,
                status: .OK,
                errorCode: nil,
                refresh: nil)
        } catch CocoaError.fileReadNoSuchFile {
            return missingTexture()
        } catch {
            return .init(data: nil, etag: nil, status: .ERROR_OTHER, errorCode: "FIXTURE_READ", refresh: nil)
        }
    }

    private func loadDataFile(_ url: URL) -> MCDataLoaderResult {
        do {
            return .init(
                data: try Data(contentsOf: url, options: .mappedIfSafe),
                etag: nil,
                status: .OK,
                errorCode: nil,
                refresh: nil)
        } catch CocoaError.fileReadNoSuchFile {
            return missingData()
        } catch {
            return .init(data: nil, etag: nil, status: .ERROR_OTHER, errorCode: "FIXTURE_READ", refresh: nil)
        }
    }

    private func missingTexture(status: MCLoaderStatus = .ERROR_404) -> MCTextureLoaderResult {
        .init(data: nil, etag: nil, status: status, errorCode: "FIXTURE_MISSING", refresh: nil)
    }

    private func missingData(status: MCLoaderStatus = .ERROR_404) -> MCDataLoaderResult {
        .init(data: nil, etag: nil, status: status, errorCode: "FIXTURE_MISSING", refresh: nil)
    }

    private func fulfilled<T>(_ value: T) -> DJFuture<T> {
        let promise = DJPromise<T>()
        promise.setValue(value)
        return promise.getFuture()
    }

    private func reportMissing(_ kind: String, _ value: String) {
        fputs("FixtureLoader missing \(kind): \(value) under \(rootURL.path)\n", stderr)
    }
}
