//
//  MCTextureAtlasProvider.swift
//  MapCore
//
//  Created by Stefan Mitterrutzner on 30.05.2025.
//

import MapCoreSharedModule

#if canImport(UIKit)
    import UIKit
    public typealias PlatformImage = UIImage
#elseif canImport(AppKit) && !canImport(UIKit)
    import AppKit
    public typealias PlatformImage = NSImage
#endif

public enum MCTextureAtlasProvider {

    public static func createTextureAtlas(
        images: [String: PlatformImage],
        maxAtlasSize: CGSize = CGSize(width: 4096, height: 4096),
        spacing: Int32 = 1,
        generateMipmaps: Bool = true
    ) -> [MCTextureAtlas] {
        let packerResult = MCRectanglePacker.pack(
            images.mapValues {
                MCVec2I(x: Int32($0.size.width), y: Int32($0.size.height))
            },
            maxPageSize: .init(x: Int32(maxAtlasSize.width), y: Int32(maxAtlasSize.height)),
            spacing: spacing
        )

        return packerResult.compactMap { page -> MCTextureAtlas? in
            let sizes = page.uvs.values.map { CGSize(width: CGFloat($0.x + $0.width), height: CGFloat($0.y + $0.height)) }
            let maxWidth = sizes.map(\.width).max() ?? 0.0
            let maxHeight = sizes.map(\.height).max() ?? 0.0
            let canvasSize = CGSize(width: maxWidth, height: maxHeight)

            guard let combinedImage = drawImages(images: images, uvs: page.uvs, canvasSize: canvasSize) else {
                assertionFailure("Could not create image atlas")
                return nil
            }

            #if canImport(UIKit)
                let cgImage = combinedImage.cgImage
            #elseif canImport(AppKit) && !canImport(UIKit)
                let cgImage = combinedImage.mcCgImage
            #endif
            guard let cgImage else {
                assertionFailure("Combined image has no CGImage representation")
                return nil
            }

            return MCTextureAtlas(
                uvMap: page.uvs,
                texture: try? TextureHolder(cgImage, generateMipmaps: generateMipmaps)
            )
        }
    }

    private static func drawImages(
        images: [String: PlatformImage],
        uvs: [String: MCRectI],
        canvasSize: CGSize
    ) -> PlatformImage? {
        #if canImport(UIKit)
            UIGraphicsBeginImageContextWithOptions(canvasSize, false, 1.0)
            defer { UIGraphicsEndImageContext() }

            for (key, rect) in uvs {
                if let image = images[key] {
                    let cgRect = CGRect(
                        x: CGFloat(rect.x),
                        y: CGFloat(rect.y),
                        width: CGFloat(rect.width),
                        height: CGFloat(rect.height)
                    )
                    image.draw(in: cgRect)
                }
            }

            return UIGraphicsGetImageFromCurrentImageContext()

        #elseif canImport(AppKit) && !canImport(UIKit)
            // lockFocus can produce HDR/16-bit SVG rasters that Metal's image loader rejects.
            guard
                let bitmap = NSBitmapImageRep(
                    bitmapDataPlanes: nil,
                    pixelsWide: Int(canvasSize.width), pixelsHigh: Int(canvasSize.height),
                    bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                    colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0),
                let context = NSGraphicsContext(bitmapImageRep: bitmap)
            else { return nil }
            NSGraphicsContext.saveGraphicsState()
            defer { NSGraphicsContext.restoreGraphicsState() }
            NSGraphicsContext.current = context
            context.cgContext.clear(CGRect(origin: .zero, size: canvasSize))
            let image = NSImage(size: canvasSize)

            for (key, rect) in uvs {
                if let img = images[key] {
                    let destRect = CGRect(
                        x: CGFloat(rect.x),
                        y: CGFloat(rect.y),
                        width: CGFloat(rect.width),
                        height: CGFloat(rect.height)
                    )
                    img.draw(in: destRect, from: .zero, operation: .sourceOver, fraction: 1.0)
                }
            }

            image.addRepresentation(bitmap)
            return image

        #else
            return nil
        #endif
    }
}
