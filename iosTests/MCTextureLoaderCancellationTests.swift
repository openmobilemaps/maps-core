import Foundation
import XCTest

@testable import MapCore

final class MCTextureLoaderCancellationTests: XCTestCase {
    func testLateCancellationKeepsReplacementTaskRegistered() {
        for texture in [false, true] {
            let configuration = URLSessionConfiguration.ephemeral
            configuration.protocolClasses = [PendingTileURLProtocol.self]
            let callbacks = OperationQueue()
            callbacks.maxConcurrentOperationCount = 1
            callbacks.isSuspended = true
            let session = URLSession(configuration: configuration, delegate: nil, delegateQueue: callbacks)
            defer { session.invalidateAndCancel() }
            let loader = MCTextureLoader(urlSession: session)
            let url = "https://terrain.test/tile"
            let oldFinished = expectation(description: "Old request completes")
            let newFinished = expectation(description: "Replacement can still be cancelled")
            func start(_ finished: XCTestExpectation) {
                if texture {
                    loader.loadTextureAsync(url, etag: nil)
                        .then { _ in
                            finished.fulfill()
                            return nil
                        }
                } else {
                    loader.loadDataAsync(url, etag: nil)
                        .then { _ in
                            finished.fulfill()
                            return nil
                        }
                }
            }
            start(oldFinished)
            loader.cancel(url)
            // Hold the cancellation callback until a replacement occupies the same URL.
            start(newFinished)
            let replacement = loader.taskQueue.sync { loader.tasks[url] }
            XCTAssertNotNil(replacement)
            callbacks.isSuspended = false
            wait(for: [oldFinished], timeout: 5)
            let registered = loader.taskQueue.sync { loader.tasks[url] }
            XCTAssertTrue(registered === replacement)
            loader.cancel(url)
            wait(for: [newFinished], timeout: 5)
            XCTAssertNil(loader.taskQueue.sync { loader.tasks[url] })
        }
    }
}

private final class PendingTileURLProtocol: URLProtocol, @unchecked Sendable {
    override class func canInit(with request: URLRequest) -> Bool { true }
    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }
    override func startLoading() {}
    override func stopLoading() {}
}
