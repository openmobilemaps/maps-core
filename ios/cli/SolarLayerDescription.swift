import CoreFoundation
import Foundation
import MapCore
import MapCoreSharedModule
import MapsXR
import MapsXRSharedModule

/// Parsed `solar-path` CLI layer configuration.
final class SolarLayerDescription: @unchecked Sendable {
    private static let supportedStartMillis: Int64 = 1_262_304_000_000
    private static let supportedEndMillis: Int64 = 4_449_513_600_000

    private struct Failure: Error, CustomStringConvertible {
        let description: String
    }

    private struct Atmosphere: Sendable {
        let pressureHpa: Double
        let temperatureCelsius: Double
        let deltaTSeconds: Double?
    }

    private struct RGBA: Sendable {
        let red: Float
        let green: Float
        let blue: Float
        let alpha: Float

        var color: MCColor {
            MCColor(r: red, g: green, b: blue, a: alpha)
        }
    }

    private struct StyleOverrides: Sendable {
        let sunPathColor: RGBA?
        let sunPathWidthPixels: Float?
        let sunColor: RGBA?
        let sunAngularDiameterDegrees: Float?
        let sunMinimumDiameterPixels: Float?
        let occludedOpacity: Float?
        let labelFontSizePixels: Float?
        let moonColor: RGBA?
        let moonAngularDiameterDegrees: Float?
        let moonMinimumDiameterPixels: Float?
        let moonPathWidthPixels: Float?
    }

    private let timeZoneId: String
    private let timestampMillis: Int64?
    private let atmosphere: Atmosphere?
    private let styleOverrides: StyleOverrides?

    init(json: [String: Any]) throws {
        guard let timeZoneId = json["timeZone"] as? String,
            !timeZoneId.isEmpty,
            TimeZone(identifier: timeZoneId) != nil
        else {
            throw Failure(description: "solar-path requires a valid IANA timeZone")
        }
        self.timeZoneId = timeZoneId

        let timestampValue = json["timestampMillis"]
        let dateTimeValue = json["dateTime"]
        if timestampValue != nil, dateTimeValue != nil {
            throw Failure(description: "solar-path accepts either dateTime or timestampMillis, not both")
        }
        if let timestampValue {
            guard let timestampNumber = Self.number(timestampValue) else {
                throw Failure(description: "solar-path timestampMillis must be numeric")
            }
            timestampMillis = try Self.validatedTimestampMillis(timestampNumber.doubleValue)
        } else if let dateTimeValue {
            guard let dateTimeText = dateTimeValue as? String else {
                throw Failure(description: "solar-path dateTime must be an ISO-8601 string")
            }
            timestampMillis = try Self.validatedTimestampMillis(Self.parseISO8601Milliseconds(dateTimeText))
        } else {
            timestampMillis = nil
        }

        if let atmosphereJson = json["atmosphere"] as? [String: Any] {
            guard let pressureHpa = Self.double(atmosphereJson["pressureHpa"]),
                let temperatureCelsius = Self.double(atmosphereJson["temperatureCelsius"])
            else {
                throw Failure(description: "solar-path atmosphere requires pressureHpa and temperatureCelsius")
            }
            atmosphere = Atmosphere(
                pressureHpa: pressureHpa,
                temperatureCelsius: temperatureCelsius,
                deltaTSeconds: try Self.optionalDouble(atmosphereJson, key: "deltaTSeconds"))
        } else if json["atmosphere"] != nil {
            throw Failure(description: "solar-path atmosphere must be an object")
        } else {
            atmosphere = nil
        }

        if let styleJson = json["style"] as? [String: Any] {
            styleOverrides = StyleOverrides(
                sunPathColor: try Self.color(styleJson["sunPathColor"], name: "sunPathColor"),
                sunPathWidthPixels: try Self.optionalFloat(styleJson, key: "sunPathWidthPixels"),
                sunColor: try Self.color(styleJson["sunColor"], name: "sunColor"),
                sunAngularDiameterDegrees: try Self.optionalFloat(styleJson, key: "sunAngularDiameterDegrees"),
                sunMinimumDiameterPixels: try Self.optionalFloat(styleJson, key: "sunMinimumDiameterPixels"),
                occludedOpacity: try Self.optionalFloat(styleJson, key: "occludedOpacity"),
                labelFontSizePixels: try Self.optionalFloat(styleJson, key: "labelFontSizePixels"),
                moonColor: try Self.color(styleJson["moonColor"], name: "moonColor"),
                moonAngularDiameterDegrees: try Self.optionalFloat(styleJson, key: "moonAngularDiameterDegrees"),
                moonMinimumDiameterPixels: try Self.optionalFloat(styleJson, key: "moonMinimumDiameterPixels"),
                moonPathWidthPixels: try Self.optionalFloat(styleJson, key: "moonPathWidthPixels"))
        } else if json["style"] != nil {
            throw Failure(description: "solar-path style must be an object")
        } else {
            styleOverrides = nil
        }
    }

    func makeLayer(fontLoader: MCFontLoaderInterface) throws -> MCLayerInterface {
        let solarLayer = SolarPathLayerFactory.create(iconProvider: SolarIconProvider(), fontLoader: fontLoader)
        try Self.requireAccepted(solarLayer.start(timeZoneId), operation: "start")

        if let timestampMillis {
            try Self.requireAccepted(solarLayer.setDateTime(timestampMillis), operation: "setDateTime")
        }
        if let atmosphere {
            try Self.requireAccepted(
                solarLayer.setAtmosphere(
                    XRSolarAtmosphere(
                        pressureHpa: atmosphere.pressureHpa,
                        temperatureCelsius: atmosphere.temperatureCelsius,
                        deltaTSeconds: atmosphere.deltaTSeconds.map { NSNumber(value: $0) })),
                operation: "setAtmosphere")
        }
        if let styleOverrides {
            let defaults = solarLayer.getStyle()
            let style = XRSolarPathStyle(
                sunPathColor: styleOverrides.sunPathColor?.color ?? defaults.sunPathColor,
                sunPathWidthPixels: styleOverrides.sunPathWidthPixels ?? defaults.sunPathWidthPixels,
                sunColor: styleOverrides.sunColor?.color ?? defaults.sunColor,
                sunAngularDiameterDegrees: styleOverrides.sunAngularDiameterDegrees
                    ?? defaults.sunAngularDiameterDegrees,
                sunMinimumDiameterPixels: styleOverrides.sunMinimumDiameterPixels
                    ?? defaults.sunMinimumDiameterPixels,
                occludedOpacity: styleOverrides.occludedOpacity ?? defaults.occludedOpacity,
                labelFontSizePixels: styleOverrides.labelFontSizePixels ?? defaults.labelFontSizePixels,
                moonColor: styleOverrides.moonColor?.color ?? defaults.moonColor,
                moonAngularDiameterDegrees: styleOverrides.moonAngularDiameterDegrees ?? defaults.moonAngularDiameterDegrees,
                moonMinimumDiameterPixels: styleOverrides.moonMinimumDiameterPixels ?? defaults.moonMinimumDiameterPixels,
                moonPathWidthPixels: styleOverrides.moonPathWidthPixels ?? defaults.moonPathWidthPixels)
            try Self.requireAccepted(solarLayer.setStyle(style), operation: "setStyle")
        }

        guard let layer = solarLayer.asLayerInterface() else {
            throw Failure(description: "solar-path could not create its layer bridge")
        }
        let selectedTime = timestampMillis.map { String($0) } ?? "current"
        print("solar-path timeZone=\(timeZoneId) timestampMillis=\(selectedTime)")
        return layer
    }

    private static func requireAccepted(
        _ result: XRSolarOperationResult,
        operation: String
    ) throws {
        guard result.accepted else {
            throw Failure(
                description: "solar-path \(operation) failed: \(result.message ?? String(describing: result.error))")
        }
    }

    private static func parseISO8601Milliseconds(_ value: String) throws -> Int64 {
        let fractional = ISO8601DateFormatter()
        fractional.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
        let standard = ISO8601DateFormatter()
        standard.formatOptions = [.withInternetDateTime]
        guard let date = fractional.date(from: value) ?? standard.date(from: value) else {
            throw Failure(description: "solar-path dateTime must be an ISO-8601 instant with an explicit time and offset")
        }
        return Int64((date.timeIntervalSince1970 * 1_000.0).rounded())
    }

    private static func validatedTimestampMillis(_ value: Double) throws -> Int64 {
        guard value.isFinite,
            value.rounded() == value,
            value >= Double(supportedStartMillis),
            value < Double(supportedEndMillis)
        else {
            throw Failure(description: "solar-path timestampMillis must be an integer within 2010-2110")
        }
        return Int64(value)
    }

    private static func validatedTimestampMillis(_ value: Int64) throws -> Int64 {
        guard value >= supportedStartMillis, value < supportedEndMillis else {
            throw Failure(description: "solar-path dateTime must be within 2010-2110")
        }
        return value
    }

    private static func number(_ value: Any?) -> NSNumber? {
        guard let number = value as? NSNumber,
            CFGetTypeID(number) != CFBooleanGetTypeID()
        else {
            return nil
        }
        return number
    }

    private static func double(_ value: Any?) -> Double? {
        number(value)?.doubleValue
    }

    private static func optionalDouble(_ json: [String: Any], key: String) throws -> Double? {
        guard let value = json[key] else { return nil }
        guard let result = double(value) else {
            throw Failure(description: "solar-path \(key) must be numeric")
        }
        return result
    }

    private static func optionalFloat(_ json: [String: Any], key: String) throws -> Float? {
        try optionalDouble(json, key: key).map(Float.init)
    }

    private static func color(_ value: Any?, name: String) throws -> RGBA? {
        guard let value else { return nil }
        guard let values = value as? [Any], values.count == 4 else {
            throw Failure(description: "solar-path style \(name) must be [r, g, b, a]")
        }
        let components = values.compactMap { double($0) }
        guard components.count == 4,
            components.allSatisfy({ $0.isFinite && (0.0...1.0).contains($0) })
        else {
            throw Failure(description: "solar-path style \(name) components must be numeric and between 0 and 1")
        }
        return RGBA(
            red: Float(components[0]),
            green: Float(components[1]),
            blue: Float(components[2]),
            alpha: Float(components[3]))
    }
}
