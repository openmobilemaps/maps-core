#pragma once

// Internal camera capability used by the shared direct-touch recognizer.
class TiltGestureTarget {
  public:
    virtual ~TiltGestureTarget() = default;
    virtual bool isTiltGestureEnabled() = 0;
    virtual void applyTiltGesture(float deltaPoints) = 0;
};
