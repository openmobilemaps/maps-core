/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#if canImport(UIKit)
    import UIKit

    enum RasterTileDebugOverlay {
        static func draw(for url: String, size: CGSize, wasCached: Bool, in ctx: UIGraphicsRendererContext) {
            ctx.cgContext.setStrokeColor(UIColor.black.cgColor)
            ctx.cgContext.setLineWidth(2.0)
            ctx.cgContext.stroke(.init(origin: .init(), size: size).inset(by: .init()))

            let label = label(for: url)
            let font = UIFont.monospacedSystemFont(ofSize: max(10.0, min(16.0, size.width / 22.0)), weight: .bold)
            let attrs: [NSAttributedString.Key: Any] = [
                .font: font,
                .foregroundColor: UIColor.white,
            ]
            let labelSize = (label as NSString).size(withAttributes: attrs)
            let padding: CGFloat = max(4.0, min(size.width, size.height) * 0.025)
            let horizontalPadding = padding * 2.0
            let labelBackgroundColor = wasCached ? UIColor.darkGray.withAlphaComponent(0.85) : UIColor(red: 1, green: 0, blue: 0.55, alpha: 1)
            let labelRect = CGRect(
                x: padding,
                y: padding,
                width: min(size.width - padding * 2, labelSize.width + horizontalPadding * 2),
                height: labelSize.height + padding
            )
            ctx.cgContext.setFillColor(labelBackgroundColor.cgColor)
            ctx.cgContext.fill(labelRect)

            label.draw(
                with: labelRect.insetBy(dx: horizontalPadding, dy: padding / 2),
                options: .usesLineFragmentOrigin,
                attributes: attrs,
                context: nil
            )
        }

        private static func label(for urlString: String) -> String {
            if let label = rasterDebugOverlayLabelFromKeyValuePairs(in: urlString) {
                return label
            }

            guard let components = URLComponents(string: urlString) else {
                return "tile"
            }

            if let queryItems = components.queryItems {
                if let x = queryItems.firstValue(named: "x"),
                    let y = queryItems.firstValue(named: "y"),
                    let z = queryItems.firstValue(named: "z")
                {
                    return "z=\(z) x=\(x) y=\(y)"
                }
            }

            let pathComponents = components.path
                .split(separator: "/")
                .map(String.init)

            if pathComponents.count >= 3,
                let z = rasterDebugTileCoordinate(from: pathComponents[pathComponents.count - 3]),
                let x = rasterDebugTileCoordinate(from: pathComponents[pathComponents.count - 2]),
                let y = rasterDebugTileCoordinate(from: pathComponents[pathComponents.count - 1])
            {
                return "z=\(z) x=\(x) y=\(y)"
            }

            return "tile"
        }

        private static func rasterDebugOverlayLabelFromKeyValuePairs(in urlString: String) -> String? {
            let values =
                urlString
                .split(whereSeparator: { $0 == "?" || $0 == "&" })
                .reduce(into: [String: String]()) { result, part in
                    guard let separatorIndex = part.firstIndex(of: "=") else { return }
                    let key = part[..<separatorIndex].lowercased()
                    let valueStartIndex = part.index(after: separatorIndex)
                    guard key == "x" || key == "y" || key == "z" else { return }
                    result[String(key)] = String(part[valueStartIndex...])
                }

            guard let x = values["x"], let y = values["y"], let z = values["z"] else {
                return nil
            }

            return "z=\(z) x=\(x) y=\(y)"
        }

        private static func rasterDebugTileCoordinate(from component: String) -> Int? {
            let stem = (component as NSString).deletingPathExtension
            let digits = stem.prefix { character in
                character.unicodeScalars.allSatisfy { CharacterSet.decimalDigits.contains($0) }
            }
            guard !digits.isEmpty else { return nil }
            return Int(String(digits))
        }
    }

    private extension Array where Element == URLQueryItem {
        func firstValue(named name: String) -> String? {
            first { $0.name.caseInsensitiveCompare(name) == .orderedSame }?.value
        }
    }
#endif
