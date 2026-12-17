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
import ImageIO
@preconcurrency import MetalKit
import MetalPerformanceShaders

#if canImport(UIKit)
    import UIKit
#elseif canImport(AppKit) && !canImport(UIKit)
    import AppKit
#endif

enum MetalTextureDecoder {
    // For 1-, 2-, and 4-bit indexed PNGs, ImageIO can label premultiplied RGB as straight.
    // Redrawing into a premultiplied CGContext then applies alpha twice, darkening translucent pixels.
    // Decoding the PNG bytes with MetalKit preserves straight RGB until the caller requests premultiplication.
    private static func hasPackedPNGPalette(_ data: Data) -> Bool {
        // Check the PNG signature, then the IHDR bit depth at byte 24 and color type at byte 25 (3 = indexed).
        // https://www.w3.org/TR/png-3/#5PNG-file-signature and https://www.w3.org/TR/png-3/#11IHDR
        data.count >= 26 && data.starts(with: [137, 80, 78, 71, 13, 10, 26, 10])
            && data[data.startIndex + 24] < 8 && data[data.startIndex + 25] == 3
    }

    static func decode(_ data: Data, generateMipmaps: Bool) throws -> MTLTexture {
        guard !data.isEmpty else { throw TextureHolderError.emptyData }
        if hasPackedPNGPalette(data) {
            let texture = try MetalContext.current.textureLoader.newTexture(data: data, options: [.SRGB: false])
            return try makePremultipliedTexture(from: texture, generateMipmaps: generateMipmaps)
        }
        #if canImport(UIKit)
            let image = UIImage(data: data)?.cgImage
        #else
            let image = NSImage(data: data)?.mcCgImage
        #endif
        if let image {
            return try decode(image, generateMipmaps: generateMipmaps)
        }
        let texture = try MetalContext.current.textureLoader.newTexture(data: data, options: [.SRGB: false])
        return try makePremultipliedTexture(from: texture, generateMipmaps: generateMipmaps)
    }

    static func load(named name: String, scaleFactor: Double, bundle: Bundle?, generateMipmaps: Bool) throws -> MTLTexture {
        #if canImport(UIKit)
            let image = UIImage(named: name, in: bundle, compatibleWith: UITraitCollection(displayScale: CGFloat(scaleFactor)))?.cgImage
        #else
            let transform = NSAffineTransform()
            transform.scale(by: CGFloat(scaleFactor))
            let image = (bundle ?? .main).image(forResource: NSImage.Name(name))?
                .cgImage(forProposedRect: nil, context: nil, hints: [.ctm: transform])
        #endif
        if let image {
            return try decode(image, generateMipmaps: generateMipmaps)
        }
        let texture = try MetalContext.current.textureLoader.newTexture(name: name, scaleFactor: scaleFactor, bundle: bundle, options: [.SRGB: false])
        return try makePremultipliedTexture(from: texture, generateMipmaps: generateMipmaps)
    }

    static func decode(_ cgImage: CGImage, generateMipmaps: Bool) throws -> MTLTexture {
        // Keep opaque imagery and single-channel tiles in their native texture format.
        if !generateMipmaps, [.none, .noneSkipFirst, .noneSkipLast].contains(cgImage.alphaInfo),
            let texture = try? MetalContext.current.textureLoader.newTexture(cgImage: cgImage, options: [.SRGB: false])
        {
            return texture
        }
        let width = cgImage.width
        let height = cgImage.height
        let bytesPerRow = width * 4
        let colorSpace = CGColorSpaceCreateDeviceRGB()
        let bitmapInfo: UInt32 =
            CGImageAlphaInfo.premultipliedLast.rawValue
            | CGBitmapInfo.byteOrder32Big.rawValue
        guard
            let context = CGContext(
                data: nil,
                width: width,
                height: height,
                bitsPerComponent: 8,
                bytesPerRow: bytesPerRow,
                space: colorSpace,
                bitmapInfo: bitmapInfo
            )
        else {
            throw TextureHolderError.emptyData
        }
        context.setBlendMode(.copy)
        context.draw(cgImage, in: CGRect(x: 0, y: 0, width: width, height: height))
        guard let bytes = context.data else {
            throw TextureHolderError.emptyData
        }
        return try withExtendedLifetime(context) {
            let pixels = Data(bytesNoCopy: bytes, count: bytesPerRow * height, deallocator: .none)
            return try makeRgbaTexture(pixels, width: width, height: height, generateMipmaps: generateMipmaps)
        }
    }

    private static func makePremultipliedTexture(from texture: MTLTexture, generateMipmaps: Bool) throws -> MTLTexture {
        let descriptor = rgbaDescriptor(width: texture.width, height: texture.height, mipmapped: generateMipmaps)
        if !generateMipmaps { descriptor.mipmapLevelCount = texture.mipmapLevelCount }
        descriptor.storageMode = generateMipmaps ? .shared : .private
        descriptor.usage = [.shaderRead, .shaderWrite]
        guard texture.textureType == .type2D, let converted = texture.device.makeTexture(descriptor: descriptor),
            let command = MetalContext.current.commandQueue.makeCommandBuffer()
        else { throw TextureHolderError.textureCreationFailed }
        MPSImageConversion(
            device: texture.device, srcAlpha: .nonPremultiplied, destAlpha: .premultiplied,
            backgroundColor: nil, conversionInfo: nil
        )
        .encode(commandBuffer: command, sourceTexture: texture, destinationTexture: converted)
        try finishUpload(to: converted, command: command)
        return converted
    }

    static func decodeRaw(_ data: Data, generateMipmaps: Bool = false) throws -> (texture: MTLTexture, pixels: Data?) {
        guard !data.isEmpty else { throw TextureHolderError.emptyData }
        if !hasPackedPNGPalette(data), let decoded = decodeRgbaPixels(data) {
            let texture = try makeRgbaTexture(decoded.pixels, width: decoded.width, height: decoded.height, generateMipmaps: generateMipmaps)
            return (texture, decoded.pixels)
        } else {
            var options: [MTKTextureLoader.Option: Any] = [.SRGB: false]
            if generateMipmaps { options[.generateMipmaps] = true }
            let texture = try MetalContext.current.textureLoader.newTexture(data: data, options: options)
            return (texture, nil)
        }
    }

    // Read the decoded image's storage directly: drawing into a color-managed or
    // premultiplied CGContext can change the original RGB values.
    private static func decodeRgbaPixels(_ data: Data) -> (pixels: Data, width: Int, height: Int)? {
        guard let source = CGImageSourceCreateWithData(data as CFData, nil),
            let image = CGImageSourceCreateImageAtIndex(source, 0, nil),
            image.colorSpace?.model == .rgb, image.bitsPerComponent == 8,
            image.bitsPerPixel == 24 || image.bitsPerPixel == 32,
            let providerData = image.dataProvider?.data
        else { return nil }
        let width = image.width
        let height = image.height
        let stride = image.bitsPerPixel / 8
        let bytesPerRow = image.bytesPerRow
        guard let (red, green, blue, alpha, premultiplied) = Self.rgbaLayout(image) else { return nil }
        guard width > 0, height > 0, width <= Int.max / 4 / height,
            bytesPerRow >= width * stride,
            CFDataGetLength(providerData) / bytesPerRow >= height,
            let sourceBytes = CFDataGetBytePtr(providerData)
        else { return nil }
        // Already tightly packed RGBA: copy the buffer without visiting individual channels.
        if stride == 4, bytesPerRow == width * 4,
            red == 0, green == 1, blue == 2, alpha == 3, !premultiplied
        {
            return (Data(bytes: sourceBytes, count: width * height * 4), width, height)
        }
        var pixels = Data(count: width * height * 4)
        let exact = pixels.withUnsafeMutableBytes { (destination: UnsafeMutableRawBufferPointer) -> Bool in
            for y in 0..<height {
                for x in 0..<width {
                    let input = y * bytesPerRow + x * stride
                    let output = (y * width + x) * 4
                    // Non-opaque premultiplied bytes cannot recover the original RGB exactly.
                    let opacity = alpha.map { sourceBytes[input + $0] } ?? 255
                    if premultiplied && opacity != 255 { return false }
                    destination[output] = sourceBytes[input + red]
                    destination[output + 1] = sourceBytes[input + green]
                    destination[output + 2] = sourceBytes[input + blue]
                    destination[output + 3] = opacity
                }
            }
            return true
        }
        guard exact else { return nil }
        return (pixels, width, height)
    }

    // Channel offsets describe storage only; they do not perform color conversion.
    private static func rgbaLayout(_ image: CGImage) -> (red: Int, green: Int, blue: Int, alpha: Int?, premultiplied: Bool)? {
        let stride = image.bitsPerPixel / 8
        let alphaInfo = image.alphaInfo
        let alphaFirst: Bool
        switch alphaInfo {
            case .none, .last, .noneSkipLast, .premultipliedLast: alphaFirst = false
            case .first, .noneSkipFirst, .premultipliedFirst: alphaFirst = true
            default: return nil
        }
        let byteOrder = image.bitmapInfo.intersection(.byteOrderMask)
        guard
            byteOrder == .byteOrderDefault || byteOrder == .byteOrder32Big
                || (stride == 4 && byteOrder == .byteOrder32Little)
        else { return nil }
        let first = alphaFirst ? 1 : 0
        let littleEndian = byteOrder == .byteOrder32Little
        let red = littleEndian ? 3 - first : first
        let green = littleEndian ? 2 - first : first + 1
        let blue = littleEndian ? 1 - first : first + 2
        let alpha = littleEndian ? (alphaFirst ? 3 : 0) : (alphaFirst ? 0 : 3)
        let premultiplied = alphaInfo == .premultipliedFirst || alphaInfo == .premultipliedLast
        let hasAlpha = premultiplied || alphaInfo == .first || alphaInfo == .last
        guard (!alphaFirst && !hasAlpha) || stride == 4 else { return nil }
        return (red, green, blue, hasAlpha ? alpha : nil, premultiplied)
    }

    private static func rgbaDescriptor(width: Int, height: Int, mipmapped: Bool) -> MTLTextureDescriptor {
        let descriptor = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: width, height: height, mipmapped: mipmapped)
        descriptor.mipmapLevelCount = min(descriptor.mipmapLevelCount, 5)
        return descriptor
    }

    static func finishUpload(to texture: MTLTexture, command: MTLCommandBuffer? = nil, beforeGeneratingMipmaps: (MTLBlitCommandEncoder) -> Void = { _ in }) throws {
        guard texture.mipmapLevelCount > 1 || command != nil else { return }
        guard let command = command ?? MetalContext.current.commandQueue.makeCommandBuffer() else {
            throw TextureHolderError.textureCreationFailed
        }
        if texture.mipmapLevelCount > 1 {
            guard let blit = command.makeBlitCommandEncoder() else { throw TextureHolderError.textureCreationFailed }
            beforeGeneratingMipmaps(blit)
            blit.generateMipmaps(for: texture)
            blit.endEncoding()
        }
        command.commit()
        command.waitUntilCompleted()
        guard command.status == .completed else { throw TextureHolderError.textureCreationFailed }
    }

    static func makeRgbaTexture(_ rgbaData: Data, width: Int, height: Int, generateMipmaps: Bool = false) throws -> MTLTexture {
        guard width > 0, height > 0, width <= Int.max / 4 / height, rgbaData.count == width * height * 4 else {
            throw TextureHolderError.emptyData
        }
        let descriptor = rgbaDescriptor(width: width, height: height, mipmapped: generateMipmaps)
        descriptor.storageMode = .shared
        descriptor.usage = .shaderRead
        guard let texture = MetalContext.current.device.makeTexture(descriptor: descriptor) else {
            throw TextureHolderError.emptyData
        }
        rgbaData.withUnsafeBytes { bytes in
            texture.replace(
                region: MTLRegionMake2D(0, 0, width, height),
                mipmapLevel: 0,
                withBytes: bytes.baseAddress!,
                bytesPerRow: width * 4)
        }
        try finishUpload(to: texture)
        return texture
    }
}
