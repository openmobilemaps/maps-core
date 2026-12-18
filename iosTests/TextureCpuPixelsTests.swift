import DjinniSupport
import Foundation
import ImageIO
import MapCoreSharedModule
import Metal
import Testing

@testable import MapCore

struct TextureCpuPixelsTests {
    @Test func retainedDemPixelsMatchUploadedTextureAndPreserveDefaultBehavior() throws {
        let expected = Data([128, 44, 128, 255, 12, 34, 56, 255, 250, 200, 100, 255, 0, 1, 2, 255])
        let encoded = try Self.png(expected)
        let retained = try #require(GraphicsFactory().decodeTexture(encoded, retainCpuPixels: true) as? TextureHolder)
        #expect(retained.retainedCpuPixels == expected)
        #expect(retained.getTextureRgbaBytes() == expected)
        #expect(retained.getTextureWidth() == 2)
        #expect(retained.getTextureHeight() == 2)
        // A separate holder forces the existing readback path to verify upload bytes and row order.
        let uploaded = TextureHolder(retained.texture)
        #expect(uploaded.getTextureRgbaBytes() == expected)
        let withoutRetention = try #require(GraphicsFactory().decodeTexture(encoded, retainCpuPixels: false) as? TextureHolder)
        #expect(withoutRetention.retainedCpuPixels == nil)
        #expect(withoutRetention.getTextureRgbaBytes() == expected)
        let original = try TextureHolder(encoded)
        #expect(original.retainedCpuPixels == nil)
        #expect(original.getTextureRgbaBytes() == expected)
        #expect(GraphicsFactory().decodeTexture(Data(), retainCpuPixels: true) == nil)
    }

    @Test func translucentColorAndDataUseDifferentUploadBytes() throws {
        let straight = Data([255, 64, 0, 128, 255, 0, 0, 0, 0, 32, 64, 255, 0, 0, 0, 255])
        let encoded = try Self.png(straight)
        let color = try TextureHolder(encoded, generateMipmaps: true)
        #expect(color.getTextureRgbaBytes() == Data([128, 32, 0, 128, 0, 0, 0, 0, 0, 32, 64, 255, 0, 0, 0, 255]))
        try #require(color.texture.mipmapLevelCount == 2)
        var mip = [UInt8](repeating: 0, count: 4)
        color.texture.getBytes(&mip, bytesPerRow: 4, from: MTLRegionMake2D(0, 0, 1, 1), mipmapLevel: 1)
        #expect(mip[0] == 32 && mip[1] == 16 && mip[2] == 16 && (159...160).contains(mip[3]))
        let data = try TextureHolder(rawData: encoded)
        #expect(data.getTextureRgbaBytes() == straight)
        let mipmappedData = try TextureHolder(rawData: encoded, generateMipmaps: true)
        #expect(mipmappedData.texture.mipmapLevelCount == 2)
        #expect(mipmappedData.getTextureRgbaBytes() == straight)
    }

    // The same eight pixels, alternating between two translucent colors, encoded
    // as indexed PNGs with 1, 2, 4 and 8 bits per palette index.
    @Test(arguments: [
        "iVBORw0KGgoAAAANSUhEUgAAAAgAAAABAQMAAADZzn0AAAAABlBMVEXSjD0A//8y4Gv7AAAAAnRSTlMtf5YD+3oAAAAKSURBVHicYwgFAABXAFY/Qx9MAAAAAElFTkSuQmCC",
        "iVBORw0KGgoAAAANSUhEUgAAAAgAAAABAgMAAACebgfQAAAABlBMVEXSjD0A//8y4Gv7AAAAAnRSTlMtf5YD+3oAAAALSURBVHicYxAUBAAANgAjYIt7QgAAAABJRU5ErkJggg==",
        "iVBORw0KGgoAAAANSUhEUgAAAAgAAAABBAMAAAARLvJwAAAABlBMVEXSjD0A//8y4Gv7AAAAAnRSTlMtf5YD+3oAAAALSURBVHicY2AEAgAADwAFhOvO4wAAAABJRU5ErkJggg==",
        "iVBORw0KGgoAAAANSUhEUgAAAAgAAAABCAMAAADU3h9xAAAABlBMVEXSjD0A//8y4Gv7AAAAAnRSTlMtf5YD+3oAAAAMSURBVHicY2BghEAAABkABR0zRAcAAAAASUVORK5CYII=",
    ])
    func indexedTexturesApplyAlphaOnce(_ png: String) throws {
        let data = try #require(Data(base64Encoded: png))
        let straight: [UInt8] = [210, 140, 61, 45, 0, 255, 255, 127]
        let premultiplied: [UInt8] = [37, 25, 11, 45, 0, 127, 127, 127]
        for mipmaps in [false, true] {
            let color = try TextureHolder(data, generateMipmaps: mipmaps)
            let raw = try TextureHolder(rawData: data, generateMipmaps: mipmaps)
            #expect(color.getTextureRgbaBytes() == Data(Array(repeating: premultiplied, count: 4).joined()))
            #expect(raw.getTextureRgbaBytes() == Data(Array(repeating: straight, count: 4).joined()))
            #expect(color.texture.mipmapLevelCount == (mipmaps ? 4 : 1))
        }
    }

    @Test func mipmappedBitmapRegeneratesItsLevelsAfterAnUpload() throws {
        let pixels = Data(repeating: 0, count: 32 * 32 * 4)
        let holder = try TextureHolder(rgbaData: pixels, width: 32, height: 32, generateMipmaps: true)
        let texture = holder.texture
        #expect(texture.mipmapLevelCount == 5)
        holder.uploadTextureRegion(Data(repeating: 255, count: pixels.count), x: 0, y: 0, width: 32, height: 32)
        var pixel: UInt32 = 0
        texture.getBytes(&pixel, bytesPerRow: 4, from: MTLRegionMake2D(0, 0, 1, 1), mipmapLevel: 4)
        #expect(pixel == .max)
    }

    @Test func concurrentSessionDecodesTextureBurst() throws {
        let first = MCTextureLoader()
        let second = MCTextureLoader()
        defer {
            first.session.invalidateAndCancel()
            second.session.invalidateAndCancel()
        }
        let queue = first.session.delegateQueue
        #expect(queue === second.session.delegateQueue)
        #expect(queue.maxConcurrentOperationCount == ProcessInfo.processInfo.activeProcessorCount)

        let configuration = URLSessionConfiguration.ephemeral
        configuration.protocolClasses = [PixelURLProtocol.self]
        let session = URLSession(configuration: configuration, delegate: nil, delegateQueue: queue)
        defer { session.invalidateAndCancel() }
        let loader = MCTextureLoader(urlSession: session)
        #expect(loader.session === session)
        let futures = (0..<32)
            .map { index in
                loader.loadTextureAsync("https://texture.test/burst/\(index)", etag: nil, generateMipmaps: index.isMultiple(of: 2), premultiplyAlpha: true)
            }
        let expected = Data([128, 44, 128, 255, 12, 34, 56, 255, 250, 200, 100, 255, 0, 1, 2, 255])
        for (index, future) in futures.enumerated() {
            let result = try #require(future.get())
            #expect(result.status == .OK)
            let texture = try #require(result.data as? TextureHolder)
            #expect(texture.getTextureRgbaBytes() == expected)
            #expect(texture.texture.mipmapLevelCount == (index.isMultiple(of: 2) ? 2 : 1))
        }
        #expect(loader.taskQueue.sync { loader.tasks.isEmpty })

        let serialQueue = OperationQueue()
        serialQueue.maxConcurrentOperationCount = 1
        let injected = URLSession(configuration: .ephemeral, delegate: nil, delegateQueue: serialQueue)
        defer { injected.invalidateAndCancel() }
        #expect(MCTextureLoader(urlSession: injected).session.delegateQueue === serialQueue)
        #expect(serialQueue.maxConcurrentOperationCount == 1)
    }

    @Test func textureLoaderPreservesDataChannelsAtOrdinaryTileURL() throws {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.protocolClasses = [PixelURLProtocol.self]
        let session = URLSession(configuration: configuration)
        defer { session.invalidateAndCancel() }
        let loader = MCTextureLoader(urlSession: session)
        let url = "https://texture.test/tiles/1/2/3.png"
        loader.isRasterDebugModeEnabled = true
        let raw = loader.loadTexture(url, etag: nil, generateMipmaps: false, premultiplyAlpha: false)
        let rawTexture = try #require(raw.data as? TextureHolder)
        #expect(rawTexture.getTextureRgbaBytes() == PixelURLProtocol.straight)
        loader.isRasterDebugModeEnabled = false
        let color = try #require(loader.loadTextureAsync(url, etag: nil, generateMipmaps: false, premultiplyAlpha: true).get())
        let colorTexture = try #require(color.data as? TextureHolder)
        #expect(colorTexture.getTextureRgbaBytes() == Data([128, 32, 0, 128, 0, 0, 0, 0, 0, 32, 64, 255, 0, 0, 0, 255]))
    }

    private final class PixelURLProtocol: URLProtocol, @unchecked Sendable {
        static let straight = Data([255, 64, 0, 128, 255, 0, 0, 0, 0, 32, 64, 255, 0, 0, 0, 255])

        override class func canInit(with request: URLRequest) -> Bool { true }
        override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }
        override func startLoading() {
            let pixels = request.url?.path.hasPrefix("/tiles/") == true ? Self.straight : Data([128, 44, 128, 255, 12, 34, 56, 255, 250, 200, 100, 255, 0, 1, 2, 255])
            let data = try! TextureCpuPixelsTests.png(pixels)
            client?.urlProtocol(self, didReceive: HTTPURLResponse(url: request.url!, statusCode: 200, httpVersion: nil, headerFields: nil)!, cacheStoragePolicy: .notAllowed)
            client?.urlProtocol(self, didLoad: data)
            client?.urlProtocolDidFinishLoading(self)
        }
        override func stopLoading() {}
    }

    private static func png(_ pixels: Data) throws -> Data {
        let provider = try #require(CGDataProvider(data: pixels as CFData))
        let image = try #require(
            CGImage(
                width: 2, height: 2, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: 8,
                space: CGColorSpaceCreateDeviceRGB(),
                bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue | CGBitmapInfo.byteOrder32Big.rawValue),
                provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent))
        let encoded = NSMutableData()
        let destination = try #require(CGImageDestinationCreateWithData(encoded, "public.png" as CFString, 1, nil))
        CGImageDestinationAddImage(destination, image, nil)
        #expect(CGImageDestinationFinalize(destination))
        return encoded as Data

    }

}
