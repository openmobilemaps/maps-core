import AppKit
import MapCore
import MapCoreSharedModule
import MapsXR
import MapsXRSharedModule

/// The CLI supplies its own icons, just like an application using the layer.
final class SolarIconProvider: NSObject, XRSolarIconProviderInterface {
    func getSunIcon(_ color: MCColor) -> MCTextureHolderInterface? { icon("sun.max.fill", color) }
    func getMoonIcon(_ color: MCColor) -> MCTextureHolderInterface? { icon("moon.fill", color) }
    func getRiseArrow(_ color: MCColor) -> MCTextureHolderInterface? { icon("arrow.up", color) }
    func getSetArrow(_ color: MCColor) -> MCTextureHolderInterface? { icon("arrow.down", color) }

    private func icon(_ name: String, _ color: MCColor) -> MCTextureHolderInterface? {
        let tint = NSColor(srgbRed: CGFloat(color.r), green: CGFloat(color.g), blue: CGFloat(color.b), alpha: 1)
        let configuration = NSImage.SymbolConfiguration(pointSize: 48, weight: .semibold)
            .applying(NSImage.SymbolConfiguration(paletteColors: [tint]))
        guard let image = NSImage(systemSymbolName: name, accessibilityDescription: nil)?.withSymbolConfiguration(configuration),
            let cgImage = image.cgImage(forProposedRect: nil, context: nil, hints: nil)
        else { return nil }
        // SF Symbols can produce 16-bit images; the texture loader needs RGBA8.
        guard
            let bitmap = CGContext(
                data: nil, width: cgImage.width, height: cgImage.height, bitsPerComponent: 8,
                bytesPerRow: cgImage.width * 4, space: CGColorSpaceCreateDeviceRGB(),
                bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
        else { return nil }
        bitmap.draw(cgImage, in: CGRect(x: 0, y: 0, width: cgImage.width, height: cgImage.height))
        guard let rgba = bitmap.makeImage() else { return nil }
        return try? TextureHolder(rgba)
    }
}
