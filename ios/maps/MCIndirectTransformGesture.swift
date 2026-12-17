import Foundation

/// Combines independent trackpad recognizers into one two-pointer gesture.
/// The pointer location at gesture start stays the anchor, including when a
/// second recognizer joins or one recognizer ends before the other.
struct MCIndirectTransformGesture {
    enum Component: Hashable { case pinch, rotation }
    enum Phase { case began, changed, ended, cancelled }
    struct Sample {
        let phase: Phase
        let points: [CGPoint]
    }

    private var active: Set<Component> = []
    private var center: CGPoint = .zero
    private var scale: CGFloat = 1
    private var angle: CGFloat = 0
    private var pinchBase: CGFloat = 1
    private var rotationBase: CGFloat = 0

    var isActive: Bool { !active.isEmpty }

    private func sample(_ phase: Phase) -> Sample {
        let dx = 100 * scale * cos(angle)
        let dy = 100 * scale * sin(angle)
        return Sample(
            phase: phase,
            points: [
                CGPoint(x: center.x - dx, y: center.y - dy),
                CGPoint(x: center.x + dx, y: center.y + dy),
            ])
    }

    mutating func cancel() -> [Sample] {
        guard isActive else { return [] }
        let result = sample(.cancelled)
        self = Self()
        return [result]
    }

    mutating func update(component: Component, phase: Phase, value: CGFloat, center: CGPoint) -> [Sample] {
        if phase == .cancelled {
            return active.contains(component) ? cancel() : []
        }
        guard value.isFinite, component != .pinch || value > 0,
            center.x.isFinite, center.y.isFinite
        else { return cancel() }

        var result: [Sample] = []
        if phase == .began {
            guard !active.contains(component) else { return [] }
            if !isActive {
                self = Self()
                self.center = center
                // DefaultTouchHandler initializes its previous pointers on the
                // first MOVE, not DOWN. Seed it before sending transformed points.
                result = [sample(.began), sample(.changed)]
            }
            if component == .pinch { pinchBase = scale } else { rotationBase = angle }
            active.insert(component)
        } else if !active.contains(component) {
            return []
        }

        if component == .pinch {
            let nextScale = pinchBase * pow(value, 2.414)
            guard nextScale.isFinite, nextScale > 0 else { return result + cancel() }
            scale = nextScale
        } else {
            angle = rotationBase + value
        }
        result.append(sample(.changed))
        if phase == .ended {
            active.remove(component)
            if !isActive {
                result.append(sample(.ended))
                self = Self()
            }
        }
        return result
    }
}
