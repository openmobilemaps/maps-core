import Foundation
import MapCore
import MapCoreSharedModule

/// Native lines with WGS84 coordinates, independent of vector-tile styles.
struct LineLayerDescription: Decodable {
    let lines: [Line]

    struct Line: Decodable {
        let identifier: String
        let coordinates: [[Double]]
        let style: Style
    }

    struct Style: Decodable {
        let color: [Float]
        let gapColor: [Float]
        let opacity: Float
        let blur: Float
        let widthType: String
        let width: Float
        let gapWidth: Float
        let dashArray: [Float]
        let dashFade: Float
        let dashAnimationSpeed: Float
        let lineCap: String
        let lineJoin: String
        let offset: Float
        let dotted: Bool
        let dottedSkew: Float

        func nativeStyle() throws -> MCLineStyle {
            let caps: [String: MCLineCapType] = ["BUTT": .BUTT, "ROUND": .ROUND, "SQUARE": .SQUARE]
            let joins: [String: MCLineJoinType] = ["MITER": .MITER, "ROUND": .ROUND, "BEVEL": .BEVEL]
            let sizes: [String: MCSizeType] = ["SCREEN_PIXEL": .SCREEN_PIXEL, "MAP_UNIT": .MAP_UNIT]
            guard let cap = caps[lineCap], let join = joins[lineJoin], let size = sizes[widthType],
                [opacity, blur, width, gapWidth, dashFade, dashAnimationSpeed, offset, dottedSkew].allSatisfy(\.isFinite),
                dashArray.allSatisfy({ $0.isFinite && $0 >= 0 })
            else { throw Failure(description: "Invalid native line style") }
            let foreground = try rgba(color)
            let gap = try rgba(gapColor)
            return MCLineStyle(
                color: MCColorStateList(normal: foreground, highlighted: foreground),
                gapColor: MCColorStateList(normal: gap, highlighted: gap),
                opacity: opacity, blur: blur, widthType: size, width: width, gapWidth: gapWidth,
                dashArray: dashArray.map { NSNumber(value: $0) }, dashFade: dashFade,
                dashAnimationSpeed: dashAnimationSpeed, lineCap: cap, lineJoin: join,
                offset: offset, dotted: dotted, dottedSkew: dottedSkew)
        }
    }

    private struct Failure: Error, CustomStringConvertible {
        let description: String
    }

    func add(to map: MCMapInterface) throws {
        guard !lines.isEmpty else { throw Failure(description: "line layer requires lines") }
        guard let layer = MCLineLayerInterface.create() else { throw Failure(description: "Could not create line layer") }
        for line in lines {
            guard line.coordinates.count >= 2,
                line.coordinates.allSatisfy({ (2...3).contains($0.count) && $0.allSatisfy(\.isFinite) })
            else { throw Failure(description: "line requires at least two WGS84 coordinates") }
            let coordinates = line.coordinates.map {
                MCCoord(systemIdentifier: 4326, x: $0[0], y: $0[1], z: $0.count == 3 ? $0[2] : 0)
            }
            layer.add(MCLineFactory.createLine(line.identifier, coordinates: coordinates, style: try line.style.nativeStyle()))
        }
        map.addLayer(layer.asLayerInterface())
    }

    private static func rgba(_ values: [Float]) throws -> MCColor {
        guard values.count == 4, values.allSatisfy({ $0.isFinite && (0...1).contains($0) }) else {
            throw Failure(description: "colors require four RGBA components between 0 and 1")
        }
        return MCColor(r: values[0], g: values[1], b: values[2], a: values[3])
    }
}
