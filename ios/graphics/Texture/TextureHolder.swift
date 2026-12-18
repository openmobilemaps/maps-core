/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

import Foundation
import MapCoreSharedModule
@preconcurrency import MetalKit

#if canImport(UIKit)
    import UIKit
#elseif canImport(AppKit) && !canImport(UIKit)
    import AppKit
#endif

enum TextureHolderError: Error {
    case emptyData
    case textureCreationFailed
}

/// Color images use premultiplied alpha. Use `rawData` for channel-encoded images.
@objc
public class TextureHolder: NSObject, @unchecked Sendable {
    public let texture: MTLTexture
    // Serialize concurrent region uploads from external callers. The glyph atlas already holds glyphCacheMutex.
    private let uploadLock = OSLock()
    // Immutable source pixels for opted-in, read-only textures.
    let retainedCpuPixels: Data?

    let textureUsableSize: TextureUsableSize?

    init(_ texture: MTLTexture, textureUsableSize: TextureUsableSize? = nil, retainedCpuPixels: Data? = nil) {
        self.texture = texture
        self.retainedCpuPixels = retainedCpuPixels
        self.textureUsableSize = textureUsableSize
        super.init()
    }

    deinit {
        let texture = self.texture
        DispatchQueue.global(qos: .utility)
            .async {
                // access texture to make sure it gets deallocated asynchron
                _ = texture.width
            }
    }

    public convenience init(_ url: URL, textureUsableSize: TextureUsableSize? = nil, generateMipmaps: Bool = false) throws {
        try self.init(Data(contentsOf: url, options: .mappedIfSafe), textureUsableSize: textureUsableSize, generateMipmaps: generateMipmaps)
    }

    public convenience init(_ cgImage: CGImage, generateMipmaps: Bool = false) throws {
        self.init(try MetalTextureDecoder.decode(cgImage, generateMipmaps: generateMipmaps))
    }

    public convenience init(name: String, scaleFactor: Double, bundle: Bundle?, generateMipmaps: Bool = false) throws {
        self.init(try MetalTextureDecoder.load(named: name, scaleFactor: scaleFactor, bundle: bundle, generateMipmaps: generateMipmaps))
    }

    public convenience init(_ data: Data, textureUsableSize: TextureUsableSize? = nil, generateMipmaps: Bool = false, premultiplyAlpha: Bool = true) throws {
        let texture =
            try premultiplyAlpha
            ? MetalTextureDecoder.decode(data, generateMipmaps: generateMipmaps)
            : MetalTextureDecoder.decodeRaw(data, generateMipmaps: generateMipmaps).texture
        self.init(texture, textureUsableSize: textureUsableSize)
    }

    /// Loads encoded data textures without changing their channels (for example, DEMs and font distance fields).
    public convenience init(rawData data: Data, textureUsableSize: TextureUsableSize? = nil, generateMipmaps: Bool = false) throws {
        try self.init(data, textureUsableSize: textureUsableSize, generateMipmaps: generateMipmaps, premultiplyAlpha: false)
    }

    convenience init(retainingCpuPixelsFrom data: Data) throws {
        let decoded = try MetalTextureDecoder.decodeRaw(data)
        self.init(decoded.texture, retainedCpuPixels: decoded.pixels)
    }

    /// Copies RGBA8 bytes verbatim. Supply premultiplied pixels for color images.
    public convenience init(rgbaData: Data, width: Int, height: Int, retainCpuPixels: Bool = false, generateMipmaps: Bool = false) throws {
        let texture = try MetalTextureDecoder.makeRgbaTexture(rgbaData, width: width, height: height, generateMipmaps: generateMipmaps)
        self.init(texture, retainedCpuPixels: retainCpuPixels ? rgbaData : nil)
    }

    public convenience init(premultipliedData data: Data, textureUsableSize: TextureUsableSize?) throws {
        try self.init(data, textureUsableSize: textureUsableSize)
    }

    public convenience init(_ data: Data, textureUsableSize: TextureUsableSize? = nil, premultipliedData: Bool) throws {
        try self.init(data, textureUsableSize: textureUsableSize, premultiplyAlpha: premultipliedData)
    }

    // Non-throwing failable wrapper exposed to Kotlin/Native's swiftPMImport so KMP callers
    // (e.g. fluid-meteogram's animation bitmap decoding) can construct a TextureHolder without
    // going through an Obj-C bridge class. Swallows the throw and returns `nil` on failure.
    @objc(initWithData:)
    public convenience init?(data: Data) {
        self.init(data: data, generateMipmaps: false)
    }

    @objc(initWithData:generateMipmaps:)
    public convenience init?(data: Data, generateMipmaps: Bool) {
        self.init(data: data, generateMipmaps: generateMipmaps, premultiplyAlpha: true)
    }

    @objc(initWithData:generateMipmaps:premultiplyAlpha:)
    public convenience init?(data: Data, generateMipmaps: Bool, premultiplyAlpha: Bool) {
        do {
            try self.init(data, textureUsableSize: nil, generateMipmaps: generateMipmaps, premultiplyAlpha: premultiplyAlpha)
        } catch {
            return nil
        }
    }

    @objc(initWithRawImageData:)
    public convenience init?(rawImageData: Data) {
        do {
            try self.init(rawData: rawImageData)
        } catch {
            return nil
        }
    }

    @objc(initWithPremultipliedData:)
    public convenience init?(premultipliedData data: Data) {
        do {
            try self.init(premultipliedData: data, textureUsableSize: nil)
        } catch {
            return nil
        }
    }

    /// Uploads a tightly packed, premultiplied RGBA8 bitmap.
    @objc(initWithBitmapData:width:height:)
    public convenience init?(bitmapData data: Data, width: Int, height: Int) {
        self.init(bitmapData: data, width: width, height: height, generateMipmaps: false)
    }

    @objc(initWithBitmapData:width:height:generateMipmaps:)
    public convenience init?(bitmapData data: Data, width: Int, height: Int, generateMipmaps: Bool) {
        guard width > 0, height > 0, width <= data.count / height / 4,
            let texture = try? MetalTextureDecoder.makeRgbaTexture(data.prefix(width * height * 4), width: width, height: height, generateMipmaps: generateMipmaps)
        else { return nil }
        self.init(texture)
    }

    public convenience init(_ size: CGSize, drawCallback: (CGContext) -> Void) throws {
        guard size.width > 0, size.height > 0 else {
            throw TextureHolderError.emptyData
        }

        let width: Int = Int(size.width)
        let height: Int = Int(size.height)

        let bytesPerPixel = 4
        let bytesPerRow = bytesPerPixel * width
        let length = bytesPerRow * height
        guard let imageData = calloc(width * height, 4) else {
            throw TextureHolderError.emptyData
        }

        let data = NSMutableData(bytesNoCopy: imageData, length: length, freeWhenDone: true)

        let colorSpace = CGColorSpaceCreateDeviceRGB()
        let bitmapInfo = CGBitmapInfo(rawValue: CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.premultipliedLast.rawValue)

        guard let context = CGContext(data: data.mutableBytes, width: width, height: height, bitsPerComponent: 8, bytesPerRow: bytesPerRow, space: colorSpace, bitmapInfo: bitmapInfo.rawValue) else {
            throw TextureHolderError.emptyData
        }

        context.translateBy(x: 0, y: size.height)
        context.scaleBy(x: 1.0, y: -1.0)

        #if canImport(UIKit)
            UIGraphicsPushContext(context)
            drawCallback(context)
            UIGraphicsPopContext()
        #elseif canImport(AppKit) && !canImport(UIKit)
            let graphicsContext = NSGraphicsContext(cgContext: context, flipped: false)
            NSGraphicsContext.saveGraphicsState()
            NSGraphicsContext.current = graphicsContext
            drawCallback(context)
            NSGraphicsContext.restoreGraphicsState()
        #else
            drawCallback(context)
        #endif

        try self.init(rgbaData: data as Data, width: width, height: height)
    }
}

extension TextureHolder: MCMutableTextureHolderInterface {
    public func uploadTextureRegion(_ rgbaBytes: Data, x: Int32, y: Int32, width: Int32, height: Int32) {
        uploadLock.lock()
        defer { uploadLock.unlock() }
        let region = MTLRegionMake2D(Int(x), Int(y), Int(width), Int(height))
        let bytesPerRow = Int(width) * 4
        guard x >= 0, y >= 0, width > 0, height > 0,
            region.origin.x + region.size.width <= texture.width, region.origin.y + region.size.height <= texture.height,
            rgbaBytes.count / bytesPerRow >= Int(height)
        else { return }
        rgbaBytes.withUnsafeBytes { bytes in
            guard texture.mipmapLevelCount > 1 else {
                texture.replace(region: region, mipmapLevel: 0, withBytes: bytes.baseAddress!, bytesPerRow: bytesPerRow)
                return
            }
            // Order the patch and its mip levels together behind earlier frames that sample this texture.
            guard let patch = texture.device.makeBuffer(bytes: bytes.baseAddress!, length: bytesPerRow * Int(height), options: .storageModeShared) else {
                assertionFailure("Failed to allocate texture update")
                return
            }
            do {
                try MetalTextureDecoder.finishUpload(to: texture) { blit in
                    blit.copy(
                        from: patch, sourceOffset: 0, sourceBytesPerRow: bytesPerRow, sourceBytesPerImage: 0, sourceSize: region.size,
                        to: texture, destinationSlice: 0, destinationLevel: 0, destinationOrigin: region.origin)
                }
            } catch {
                assertionFailure("Failed to update texture mipmaps")
            }
        }
    }

    public func asTextureHolder() -> MCTextureHolderInterface? {
        self
    }
}

extension TextureHolder: MCTextureHolderInterface {
    public func clearFromGraphics() {
    }

    public func attachToGraphics() -> Int32 { 0 }

    public func getImageWidth() -> Int32 {
        Int32(texture.width)
    }

    public func getImageHeight() -> Int32 {
        Int32(texture.height)
    }

    public func getTextureWidth() -> Int32 {
        Int32(textureUsableSize?.width ?? texture.width)
    }

    public func getTextureHeight() -> Int32 {
        Int32(textureUsableSize?.height ?? texture.height)
    }

    public func getRetainedTextureRgbaBytes() -> Data { retainedCpuPixels ?? Data() }

    public func getTextureRgbaBytes() -> Data {
        if let retainedCpuPixels { return retainedCpuPixels }
        // dimensions must match getTextureWidth/getTextureHeight, which report the usable size
        let w = Int(getTextureWidth())
        let h = Int(getTextureHeight())
        guard w > 0, h > 0 else { return Data() }

        let isBgra: Bool
        switch texture.pixelFormat {
            case .rgba8Unorm, .rgba8Unorm_srgb: isBgra = false
            case .bgra8Unorm, .bgra8Unorm_srgb: isBgra = true
            default: return Data()  // compressed or non-8-bit formats are not supported
        }

        let bytesPerRow = w * 4
        var bytes = Data(count: bytesPerRow * h)

        #if os(macOS) || targetEnvironment(macCatalyst)
            let needsSynchronize = texture.storageMode == .managed
            let directlyReadable = texture.storageMode == .shared || needsSynchronize
        #else
            let needsSynchronize = false
            let directlyReadable = texture.storageMode == .shared
        #endif

        if directlyReadable {
            #if os(macOS) || targetEnvironment(macCatalyst)
                if needsSynchronize {
                    // .managed textures keep a separate CPU-side copy that Metal only updates on
                    // request; without this, getBytes below can return stale (or all-zero) data
                    // for any texture a GPU pass has written to since the last sync.
                    let context = MetalContext.current
                    guard let commandBuffer = context.commandQueue.makeCommandBuffer(),
                        let blitEncoder = commandBuffer.makeBlitCommandEncoder()
                    else { return Data() }
                    blitEncoder.synchronize(resource: texture)
                    blitEncoder.endEncoding()
                    commandBuffer.commit()
                    commandBuffer.waitUntilCompleted()
                    guard commandBuffer.status == .completed else { return Data() }
                }
            #endif
            bytes.withUnsafeMutableBytes { ptr in
                guard let baseAddress = ptr.baseAddress else { return }
                texture.getBytes(
                    baseAddress, bytesPerRow: bytesPerRow,
                    from: MTLRegionMake2D(0, 0, w, h), mipmapLevel: 0)
            }
        } else {
            // private storage (e.g. MTKTextureLoader-created textures): blit into a shared
            // buffer and read from there; this runs on the tile loading path, so the
            // synchronous wait is acceptable
            let context = MetalContext.current
            guard let buffer = context.device.makeBuffer(length: bytesPerRow * h, options: .storageModeShared),
                let commandBuffer = context.commandQueue.makeCommandBuffer(),
                let blitEncoder = commandBuffer.makeBlitCommandEncoder()
            else { return Data() }
            blitEncoder.copy(
                from: texture, sourceSlice: 0, sourceLevel: 0,
                sourceOrigin: MTLOrigin(x: 0, y: 0, z: 0),
                sourceSize: MTLSize(width: w, height: h, depth: 1),
                to: buffer, destinationOffset: 0,
                destinationBytesPerRow: bytesPerRow,
                destinationBytesPerImage: bytesPerRow * h)
            blitEncoder.endEncoding()
            commandBuffer.commit()
            commandBuffer.waitUntilCompleted()
            guard commandBuffer.status == .completed else { return Data() }
            bytes = Data(bytes: buffer.contents(), count: bytesPerRow * h)
        }

        if isBgra {
            bytes.withUnsafeMutableBytes { (ptr: UnsafeMutableRawBufferPointer) in
                guard let base = ptr.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return }
                for i in stride(from: 0, to: bytesPerRow * h, by: 4) {
                    swap(&base[i], &base[i + 2])
                }
            }
        }

        return bytes
    }
}

public extension TextureHolder {
    struct TextureUsableSize {
        let width: Int
        let height: Int
    }
}
