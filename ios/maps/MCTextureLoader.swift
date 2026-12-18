/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

import DjinniSupport
import Foundation
import MapCoreSharedModule
import OSLog

#if canImport(UIKit)
    import UIKit
#elseif canImport(AppKit) && !canImport(UIKit)
    import AppKit
#endif

private let logger = OSLog(subsystem: "maps-core", category: "MCTextureLoader")

public extension MCLoaderInterface {
    func loadTexture(_ url: String, etag: String?, generateMipmaps: Bool = false) -> MCTextureLoaderResult {
        loadTexture(url, etag: etag, generateMipmaps: generateMipmaps, premultiplyAlpha: (self as? MCTextureLoader)?.canModifyTextureData(for: url) ?? true)
    }

    func loadTextureAsync(_ url: String, etag: String?, generateMipmaps: Bool = false) -> DJFuture<MCTextureLoaderResult> {
        loadTextureAsync(url, etag: etag, generateMipmaps: generateMipmaps, premultiplyAlpha: (self as? MCTextureLoader)?.canModifyTextureData(for: url) ?? true)
    }
}

@objc open class MCTextureLoader: NSObject, MCLoaderInterface, @unchecked Sendable {
    // Image decoding runs in URLSession completion handlers. Share a bounded
    // concurrent queue so elevation and imagery do not serialize each other.
    private static let decodeQueue: OperationQueue = {
        let queue = OperationQueue()
        queue.name = "MCTextureLoader.decode"
        queue.maxConcurrentOperationCount = ProcessInfo.processInfo.activeProcessorCount
        queue.qualityOfService = .userInitiated
        return queue
    }()

    public let session: URLSession

    public var isRasterDebugModeEnabled: Bool

    public var taskQueue = DispatchQueue(label: "MCTextureLoader.tasks")
    public private(set) var tasks: [String: URLSessionTask] = [:]
    private var taskRequestIds: [String: UUID] = [:]

    public let urlCache = URLCache(memoryCapacity: 100 * 1024 * 1024, diskCapacity: 500 * 1024 * 1024, diskPath: "ch.openmobilemaps.urlcache")

    public convenience override init() {
        self.init(urlSession: nil)
    }

    public init(urlSession: URLSession?) {
        if let urlSession {
            session = urlSession
        } else {
            let sessionConfig = URLSessionConfiguration.default
            sessionConfig.urlCache = urlCache
            sessionConfig.networkServiceType = .responsiveData
            session = .init(configuration: sessionConfig, delegate: nil, delegateQueue: Self.decodeQueue)
        }

        isRasterDebugModeEnabled = UserDefaults.standard.bool(forKey: "io.openmobilemaps.debug.rastertiles.enabled")
    }

    open func loadTexture(_ url: String, etag: String?, generateMipmaps: Bool, premultiplyAlpha: Bool) -> MCTextureLoaderResult {
        let semaphore = DispatchSemaphore(value: 0)
        var result: MCTextureLoaderResult? = nil
        loadTextureAsync(url, etag: etag, generateMipmaps: generateMipmaps, premultiplyAlpha: premultiplyAlpha)
            .then { future in
                result = future.get()
                semaphore.signal()
                return nil
            }

        if semaphore.wait(timeout: .now() + 30.0) == .timedOut {
            return MCTextureLoaderResult(data: nil, etag: nil, status: .ERROR_TIMEOUT, errorCode: "SEMTIM", refresh: nil)
        }

        if let result {
            return result
        }

        return MCTextureLoaderResult(data: nil, etag: nil, status: .ERROR_OTHER, errorCode: "NRES", refresh: nil)
    }

    open func loadTextureAsync(_ url: String, etag: String?, generateMipmaps: Bool, premultiplyAlpha: Bool) -> DJFuture<MCTextureLoaderResult> {
        let urlString = url

        let promise = DJPromise<MCTextureLoaderResult>()

        guard let url = URL(string: urlString) else {
            assertionFailure("invalid url: \(urlString)")
            promise.setValue(.init(data: nil, etag: nil, status: .ERROR_NETWORK, errorCode: "IURL", refresh: nil))
            return promise.getFuture()
        }

        var urlRequest = URLRequest(url: url)

        modifyUrlRequest(request: &urlRequest)

        var wasCached = false
        if premultiplyAlpha, isRasterDebugModeEnabled,
            session.configuration.urlCache?.cachedResponse(for: urlRequest) != nil
        {
            wasCached = true
        }

        let requestId = UUID()
        var task = session.dataTask(with: urlRequest) { [weak self, wasCached] data, response_, error_ in
            guard let self else { return }

            self.taskQueue.sync {
                // A cancelled request may finish after its replacement has started.
                if self.taskRequestIds[urlString] == requestId {
                    self.tasks.removeValue(forKey: urlString)
                    self.taskRequestIds.removeValue(forKey: urlString)
                }
            }

            let result: Data? = data
            let response: HTTPURLResponse? = response_ as? HTTPURLResponse
            let error: NSError? = error_ as NSError?

            if error?.domain == NSURLErrorDomain, error?.code == NSURLErrorTimedOut {
                if #available(iOS 14.0, *) {
                    os_log("Failed to load %{public}@: Timeout", log: logger, type: .debug, url.absoluteString)
                }
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_TIMEOUT, errorCode: (error?.code).stringOrNil, refresh: nil))
                return
            }

            if error?.domain == NSURLErrorDomain, error?.code == NSURLErrorCancelled {
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_OTHER, errorCode: "Cancelled", refresh: nil))
                return
            } else if response?.statusCode == 404 {
                if #available(iOS 14.0, *) {
                    os_log("Failed to load %{public}@: 404, %{private}@", log: logger, type: .debug, url.absoluteString, String(data.map { String(data: $0, encoding: .utf8)?.prefix(1024) ?? "?" } ?? "?"))
                }
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_404, errorCode: (response?.statusCode).stringOrNil, refresh: nil))
                return
            } else if response?.statusCode == 400 {
                if #available(iOS 14.0, *) {
                    os_log("Failed to load %{public}@: 400, %{private}@", log: logger, type: .debug, url.absoluteString, String(data.map { String(data: $0, encoding: .utf8)?.prefix(1024) ?? "?" } ?? "?"))
                }
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_400, errorCode: (response?.statusCode).stringOrNil, refresh: nil))
                return
            } else if response?.statusCode == 204 {
                promise.setValue(.init(data: nil, etag: response?.etag, status: .OK, errorCode: nil, refresh: nil))
                return
            } else if response?.statusCode != 200 {
                if #available(iOS 14.0, *) {
                    os_log("Failed to load %{public}@: %{public}d, %{private}@", log: logger, type: .debug, url.absoluteString, response?.statusCode ?? 0, String(data.map { String(data: $0, encoding: .utf8)?.prefix(1024) ?? "?" } ?? "?"))
                }
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_NETWORK, errorCode: (response?.statusCode).stringOrNil, refresh: nil))
                return
            }

            guard let data = result else {
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_OTHER, errorCode: (response?.statusCode).stringOrNil, refresh: nil))
                return
            }

            promise.setValue(self.decodeTexture(data, url: urlString, etag: response?.etag, premultiplyAlpha: premultiplyAlpha, wasCached: wasCached, generateMipmaps: generateMipmaps))
        }

        taskQueue.sync {
            tasks[urlString] = task
            taskRequestIds[urlString] = requestId
        }

        modifyDataTask(task: &task)

        task.resume()
        return promise.getFuture()
    }

    open func loadData(_ url: String, etag: String?) -> MCDataLoaderResult {
        let semaphore = DispatchSemaphore(value: 0)
        var result: MCDataLoaderResult? = nil
        loadDataAsync(url, etag: etag)
            .then { future in
                result = future.get()
                semaphore.signal()
                return nil
            }

        if semaphore.wait(timeout: .now() + 30.0) == .timedOut {
            return MCDataLoaderResult(data: nil, etag: nil, status: .ERROR_TIMEOUT, errorCode: "SEMTIM", refresh: nil)
        }

        if let result {
            return result
        }

        return MCDataLoaderResult(data: nil, etag: nil, status: .ERROR_OTHER, errorCode: "NRES", refresh: nil)
    }

    open func loadDataAsync(_ url: String, etag: String?) -> DJFuture<MCDataLoaderResult> {
        let urlString = url

        let promise = DJPromise<MCDataLoaderResult>()

        guard let url = URL(string: urlString) else {
            assertionFailure("invalid url: \(urlString)")
            promise.setValue(.init(data: nil, etag: nil, status: .ERROR_NETWORK, errorCode: "IURL", refresh: nil))
            return promise.getFuture()
        }

        var urlRequest = URLRequest(url: url)

        modifyUrlRequest(request: &urlRequest)

        let requestId = UUID()
        var task = session.dataTask(with: urlRequest) { [weak self] data, response_, error_ in
            guard let self else { return }

            self.taskQueue.sync {
                // A cancelled request may finish after its replacement has started.
                if self.taskRequestIds[urlString] == requestId {
                    self.tasks.removeValue(forKey: urlString)
                    self.taskRequestIds.removeValue(forKey: urlString)
                }
            }

            let result: Data? = data
            let response: HTTPURLResponse? = response_ as? HTTPURLResponse
            let error: NSError? = error_ as NSError?

            if error?.domain == NSURLErrorDomain, error?.code == NSURLErrorTimedOut {
                if #available(iOS 14.0, *) {
                    os_log("Failed to load %{public}@: Timeout", log: logger, type: .debug, url.absoluteString)
                }
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_TIMEOUT, errorCode: (error?.code).stringOrNil, refresh: nil))
                return
            }

            if error?.domain == NSURLErrorDomain, error?.code == NSURLErrorCancelled {
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_OTHER, errorCode: "Cancelled", refresh: nil))
                return
            } else if response?.statusCode == 404 {
                if #available(iOS 14.0, *) {
                    os_log("Failed to load %{public}@: 404, %{private}@", log: logger, type: .debug, url.absoluteString, String(data.map { String(data: $0, encoding: .utf8)?.prefix(1024) ?? "?" } ?? "?"))
                }
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_404, errorCode: (response?.statusCode).stringOrNil, refresh: nil))
                return
            } else if response?.statusCode == 400 {
                if #available(iOS 14.0, *) {
                    os_log("Failed to load %{public}@: 400, %{private}@", log: logger, type: .debug, url.absoluteString, String(data.map { String(data: $0, encoding: .utf8)?.prefix(1024) ?? "?" } ?? "?"))
                }
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_400, errorCode: (response?.statusCode).stringOrNil, refresh: nil))
                return
            } else if response?.statusCode == 204 {
                promise.setValue(.init(data: nil, etag: response?.etag, status: .OK, errorCode: nil, refresh: nil))
                return
            } else if response?.statusCode != 200 {
                if #available(iOS 14.0, *) {
                    os_log("Failed to load %{public}@: %{public}d, %{private}@", log: logger, type: .debug, url.absoluteString, response?.statusCode ?? 0, String(data.map { String(data: $0, encoding: .utf8)?.prefix(1024) ?? "?" } ?? "?"))
                }
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_NETWORK, errorCode: (response?.statusCode).stringOrNil, refresh: nil))
                return
            }

            guard let data = result else {
                promise.setValue(.init(data: nil, etag: response?.etag, status: .ERROR_OTHER, errorCode: (response?.statusCode).stringOrNil, refresh: nil))
                return
            }

            promise.setValue(.init(data: data, etag: response?.etag, status: .OK, errorCode: nil, refresh: nil))
        }

        taskQueue.sync {
            tasks[urlString] = task
            taskRequestIds[urlString] = requestId
        }

        modifyDataTask(task: &task)

        task.resume()
        return promise.getFuture()
    }

    open func hasCached(_ url: String) -> NSNumber? {
        return nil
    }

    public func cancel(_ url: String) {
        self.taskQueue.sync {
            if let task = self.tasks[url] {
                task.cancel()
            }
        }
    }

    open func modifyUrlRequest(request _: inout URLRequest) {
    }

    open func modifyDataTask(task _: inout URLSessionDataTask) {
    }

    open func canModifyTextureData(for url: String) -> Bool {
        !Self.isLikelyDEMTextureURL(url)
    }

    private static func isLikelyDEMTextureURL(_ urlString: String) -> Bool {
        let lowercasedURL = urlString.lowercased()
        let demMarkers = [
            "-dem",
            "terrain-rgb",
            "terrarium",
            "mapterhorn",
        ]
        if demMarkers.contains(where: lowercasedURL.contains) {
            return true
        }

        guard let components = URLComponents(string: urlString) else {
            return false
        }

        let pathComponents = components.path
            .lowercased()
            .split(separator: "/")
            .map(String.init)

        return pathComponents.contains("dem") || pathComponents.contains("elevation")
    }

    private func decodeTexture(_ data: Data, url: String, etag: String?, premultiplyAlpha: Bool, wasCached: Bool, generateMipmaps: Bool) -> MCTextureLoaderResult {
        #if canImport(UIKit)
            if isRasterDebugModeEnabled, premultiplyAlpha, let image = UIImage(data: data),
                let texture = redrawnTexture(from: image, url: url, wasCached: wasCached, generateMipmaps: generateMipmaps)
            {
                return .init(data: texture, etag: etag, status: .OK, errorCode: nil, refresh: nil)
            }
        #endif

        do {
            let texture = try TextureHolder(data, generateMipmaps: generateMipmaps, premultiplyAlpha: premultiplyAlpha)
            return .init(data: texture, etag: etag, status: .OK, errorCode: nil, refresh: nil)
        } catch TextureHolderError.emptyData {
            return .init(data: nil, etag: etag, status: .OK, errorCode: nil, refresh: nil)
        } catch {
            guard premultiplyAlpha, let image = MCPlatformImage(data: data) else {
                return .init(data: nil, etag: etag, status: .ERROR_OTHER, errorCode: "MNL", refresh: nil)
            }
            guard let texture = redrawnTexture(from: image, url: url, wasCached: wasCached, generateMipmaps: generateMipmaps) else {
                return .init(data: nil, etag: etag, status: .ERROR_OTHER, errorCode: "UINL", refresh: nil)
            }
            return .init(data: texture, etag: etag, status: .OK, errorCode: nil, refresh: nil)
        }
    }

    private func redrawnTexture(from image: MCPlatformImage, url: String, wasCached: Bool, generateMipmaps: Bool) -> TextureHolder? {
        #if canImport(UIKit)
            let renderer = UIGraphicsImageRenderer(size: image.size)
            let redrawn = renderer.image { ctx in
                image.draw(in: .init(origin: .zero, size: image.size))
                if isRasterDebugModeEnabled {
                    RasterTileDebugOverlay.draw(for: url, size: image.size, wasCached: wasCached, in: ctx)
                }
            }
            let cgImage = redrawn.cgImage
        #else
            let redrawn = NSImage(size: image.size, flipped: false) { _ in
                image.draw(in: .init(origin: .zero, size: image.size))
                return true
            }
            let cgImage = redrawn.cgImage(forProposedRect: nil, context: nil, hints: nil)
        #endif
        guard let cgImage else { return nil }
        return try? TextureHolder(cgImage, generateMipmaps: generateMipmaps)
    }
}

extension HTTPURLResponse {
    public var etag: String? {
        let etag: String?
        if #available(iOS 13.0, *) {
            etag = value(forHTTPHeaderField: "ETag")
        } else {
            etag = allHeaderFields["ETag"] as? String
        }
        return etag
    }
}

public extension Int? {
    var stringOrNil: String {
        switch self {
            case .none:
                return ""
            case let .some(wrapped):
                return "\(wrapped)"
        }
    }
}
