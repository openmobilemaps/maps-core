#if canImport(UIKit)
    import UIKit

    /// A window that forwards Catalyst secondary-button drags to map views.
    /// All events that are not consumed by a map retain normal UIKit handling.
    open class MCMapWindow: UIWindow {
        open override func sendEvent(_ event: UIEvent) {
            if #available(iOS 13.4, *), event.type == .touches {
                var visited = Set<ObjectIdentifier>()
                for touch in event.allTouches ?? [] {
                    var view = touch.view
                    while let current = view {
                        if let map = current as? MCMapView {
                            if visited.insert(ObjectIdentifier(map)).inserted,
                                map.handleSecondaryMouseEvent(event)
                            {
                                return
                            }
                            break
                        }
                        view = current.superview
                    }
                }
            }
            super.sendEvent(event)
        }
    }
#endif
